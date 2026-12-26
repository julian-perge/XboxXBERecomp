#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = ["jsonschema==4.26.0"]
# ///
"""Checks the recomplauncher.json in a release package of a game, a .zip or a .tar.zst.

  uv run tools/launcher/check_file.py <package> [--settings settings.toml]

RecompLauncher skips a file that it cannot read, and the game then loses its setup page. The rules
are in README.md beside this script. The folder of the package holds every file of the release,
because the launcher picks one of them by name. --settings is a file that the game saved, and
every key of the manifest must be in it. The exit code is 0 when no rule is broken.
"""

import argparse
import json
import stat
import sys
import tarfile
import tomllib
import zipfile
from collections.abc import Iterator
from pathlib import Path, PurePosixPath
from typing import NamedTuple

from jsonschema import Draft7Validator
from release_file import app_executable, best

MANIFEST = "recomplauncher.json"
DISC = "--game={input:game}"
# A crash can come in as 3, 5 or 9, and a signal or a cut code as more than 125.
EXIT_CODES = {str(code) for code in range(1, 126)} - {"3", "5", "9"}


class File(NamedTuple):
    data: bytes = b""
    mode: int = 0


type Entries = dict[PurePosixPath, File | None]


def read(package: Path) -> Entries:
    """A folder has None. Read only the manifest and the property lists."""
    entries: Entries = {}
    if package.suffix == ".zip":
        with zipfile.ZipFile(package) as archive:
            for info in archive.infolist():
                path = PurePosixPath(info.filename)
                if info.is_dir():
                    entries[path] = None
                else:
                    data = archive.read(info) if path.name in (MANIFEST, "Info.plist") else b""
                    entries[path] = File(data, info.external_attr >> 16)
    else:
        with tarfile.open(package) as archive:
            for member in archive:
                path = PurePosixPath(member.name)
                entries[path] = None if member.isdir() else File()
                if path.name == MANIFEST and member.isfile():
                    entries[path] = File(archive.extractfile(member).read())
    entries.pop(PurePosixPath("."), None)
    return entries


def installed(entries: Entries) -> Entries:
    """The paths after the install: the launcher removes a folder that holds the whole package."""
    while (
        len(tops := {path.parts[0] for path in entries}) == 1
        and not next(iter(tops)).endswith(".app")
        and entries.get(PurePosixPath(*tops)) is None
    ):
        entries = {
            PurePosixPath(*path.parts[1:]): data
            for path, data in entries.items()
            if len(path.parts) > 1
        }
    return entries


def check_app(entries: Entries, app: str) -> str:
    root = PurePosixPath(app)
    if entries.get(root) is not None:
        raise ValueError(f"{app} is not a folder")
    plist = root / "Contents/Info.plist"
    if not (info := entries.get(plist)):
        raise ValueError(f"missing {plist}")
    name = app_executable(info.data)
    path = root / "Contents/MacOS" / name
    program = entries.get(path)
    if not program or stat.S_IFMT(program.mode) not in (0, stat.S_IFREG):
        raise ValueError(f"missing regular file {path}")
    if not program.mode & stat.S_IXUSR:
        raise ValueError(f"{path} is not executable")
    return name


def written_paths(manifest: dict) -> Iterator[tuple[str, str]]:
    for path in manifest.get("saves", []):
        yield "saves", path
    for path in manifest.get("prepare", {}).get("done", []):
        yield "prepare.done", path
    places = [("config", config["file"]) for config in manifest.get("config", [])]
    places += [(f"folders.{name}", listed) for name, listed in manifest.get("folders", {}).items()]
    for name, listed in places:
        for place in listed:
            for path in place.values():
                yield name, path


def below_data(path: str) -> bool:
    first, *rest = path.replace("\\", "/").rstrip("/").split("/")
    return first == "{data}" and bool(rest) and ".." not in rest


def setting_keys(manifest: dict) -> set[str]:
    keys: set[str] = set()
    for config in manifest.get("config", []):
        keys.update(*(config.get(part, {}) for part in ("ensure", "always", "new")))
        keys.update([config["game_path"]] if "game_path" in config else [])
    for row in manifest.get("settings", []):
        keys.update(row.get("defaults", {}), row.get("when", {}))
        keys.update(*(choice.get("set", {}) for choice in row.get("choices", [])))
        keys.update([row["slider"]["key"]] if "key" in row.get("slider", {}) else [])
        keys.update(action["key"] for action in row.get("bindings", {}).get("actions", []))
    return keys


def release_problems(package: Path, system: str) -> list[str]:
    names = [path.name for path in package.absolute().parent.iterdir() if path.is_file()]
    # Of equal files the launcher takes the last one that GitHub lists, so none may be equal.
    found = best(names, system)
    if found == [package.name]:
        return []
    return [f"release file: for {system} the launcher takes {' or '.join(found) or 'no file'}"]


def problems(package: Path, settings: Path | None = None) -> list[str]:
    """One line for each broken rule. A manifest that cannot be read gives only that."""
    packed = read(package)
    entries = installed(packed)
    file = entries.get(PurePosixPath(MANIFEST))
    if file is None:
        elsewhere = [str(path) for path in packed if path.name == MANIFEST]
        where = (
            f"lies at {', '.join(elsewhere)}, not beside the program"
            if elsewhere
            else "is not in the package"
        )
        return [f"{MANIFEST}: {where}"]
    try:
        # The launcher reads UTF-8 only, with or without a byte order mark.
        manifest = json.loads(file.data.decode("utf-8-sig"))
    except ValueError as error:
        return [f"{MANIFEST}: is not JSON in UTF-8: {error}"]
    schema = json.loads((Path(__file__).parent / "recomplauncher.schema.json").read_text("utf-8"))
    if errors := list(Draft7Validator(schema).iter_errors(manifest)):
        return [
            f"schema: {'/'.join(map(str, e.absolute_path)) or 'top'}: {e.message}" for e in errors
        ]

    found = []
    files = {str(path) for path, content in entries.items() if content is not None}
    files.update(path.parts[0] for path in entries if path.parts[0].endswith(".app"))
    for name in ("start", "prepare"):
        step = manifest.get(name, {"program": []})
        if DISC not in step.get("args", []):
            found.append(f"{name}.args: {DISC} is not there as one word")
        program = next((p for p in step["program"] if p in files), None)
        if not program:
            elsewhere = [str(path) for path in entries if path.name in step["program"]]
            found.append(
                f"{name}.program: none of {step['program']} is beside {MANIFEST}"
                + (f", but at {', '.join(elsewhere)}" if elsewhere else "")
            )
            continue
        executable = PurePosixPath(program).name.removesuffix(".exe")
        if program.endswith(".app"):
            try:
                executable = check_app(entries, program)
            except ValueError as error:
                found.append(f"{name}.program: {error}")
                continue
        if name == "start":
            suffix = PurePosixPath(program).suffix
            system = {".exe": "windows", ".app": "macos"}.get(suffix, "linux")
            found += release_problems(package, system)
        else:
            stamp = f"{{data}}/build/{executable}_built.txt"
            if stamp not in step.get("done", []):
                found.append(f"prepare.done: does not name {stamp}")
    found += [
        f"{n}: {p} is not below {{data}}" for n, p in written_paths(manifest) if not below_data(p)
    ]
    found += [
        f"exit_codes: {code} is not allowed, use 1 to 125 without 3, 5 and 9"
        for code in manifest.get("exit_codes", {})
        if code not in EXIT_CODES
    ]
    if settings:
        saved = tomllib.loads(settings.read_text("utf-8"))
        found += [
            f"settings: the game did not save the key {key}"
            for key in sorted(setting_keys(manifest) - saved.keys())
        ]
    return found


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("package", type=Path)
    parser.add_argument("--settings", type=Path)
    args = parser.parse_args()
    found = problems(args.package, args.settings)
    print("\n".join(f"FAIL {line}" for line in found) or f"PASS {args.package.name}")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
