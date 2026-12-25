#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = ["jsonschema==4.26.0"]
# ///
import copy
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
import urllib.request
import zipfile
from collections.abc import Callable
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent.parent / "tools" / "launcher"
sys.path.insert(0, str(TOOLS))

from check_file import problems
from release_file import pick

SAVED = HERE / "cases" / "bustinout-settings.toml"
EXE = {"bustinout": "SimsBustinOut", "urbz": "Urbz"}
DRAFTS = {path.stem: json.loads(path.read_text("utf-8")) for path in HERE.glob("cases/*.json")}
TAG = "v0.1.0-jp.3"


def package_name(draft: str) -> str:
    game, system = draft.split("-")
    return f"{EXE[game]}-{TAG}-{system}-x64.{'zip' if system == 'windows' else 'tar.zst'}"


def layout(draft: str, manifest: bytes) -> dict[str, bytes]:
    game, system = draft.split("-")
    if system == "windows":
        return {
            f"{EXE[game]}.exe": b"",
            "compiler/xbe_recomp.exe": b"",
            "recomplauncher.json": manifest,
        }
    top = f"{EXE[game]}-linux-x64"
    return {
        f"{top}/{EXE[game]}": b"",
        f"{top}/compiler/xbe_recomp": b"",
        f"{top}/recomplauncher.json": manifest,
    }


def pack(path: Path, files: dict[str, bytes]) -> Path:
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w") as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        return path
    with tarfile.open(path, "w:zst") as archive:
        for name, data in files.items():
            member = tarfile.TarInfo(name)
            member.size = len(data)
            archive.addfile(member, io.BytesIO(data))
    return path


class InAFolder(unittest.TestCase):
    def new_folder(self) -> Path:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        return Path(folder.name)

    def package(self, draft: str, manifest: dict) -> Path:
        files = layout(draft, json.dumps(manifest).encode())
        return pack(self.new_folder() / package_name(draft), files)


class Packages(InAFolder):
    def test_the_drafts_pass_side_by_side_in_one_release(self) -> None:
        self.assertEqual(len(DRAFTS), 4)
        for game in EXE:
            with self.subTest(game):
                release = self.new_folder()
                packages = [
                    self.package(draft, DRAFTS[draft]).rename(release / package_name(draft))
                    for draft in (f"{game}-windows", f"{game}-linux")
                ]
                self.assertEqual([problems(package) for package in packages], [[], []])

    def test_the_settings_that_bustin_out_saved_have_every_key_of_its_drafts(self) -> None:
        for draft in ("bustinout-windows", "bustinout-linux"):
            with self.subTest(draft):
                self.assertEqual(problems(self.package(draft, DRAFTS[draft]), SAVED), [])

    def test_a_manifest_that_breaks_a_rule_fails_with_a_line_that_names_the_rule(self) -> None:
        def put(*keys_and_value) -> Callable[[dict], None]:
            *path, last, value = keys_and_value

            def change(manifest: dict) -> None:
                for key in path:
                    manifest = manifest[key]
                manifest[last] = value

            return change

        two_words = ["--game", "{input:game}"]
        broken = {
            "schema: start/program": put("start", "program", "Urbz.exe"),
            "start.program: ": put("start", "program", ["Other.exe"]),
            "prepare.program: ": put("prepare", "program", ["Other.exe"]),
            "start.args: ": put("start", "args", two_words),
            "prepare.args: ": put("prepare", "args", ["--prepare", *two_words]),
            "prepare.done: does not name {data}/build/": put(
                "prepare", "done", ["{data}/build/game.txt"]
            ),
            "saves: {install}/saves is not below {data}": put("saves", ["{install}/saves"]),
            "saves: {data}/../saves is not below {data}": put("saves", ["{data}/../saves"]),
            "saves: {data} is not below {data}": put("saves", ["{data}"]),
            "folders.logs: ": put("folders", "logs", [{"path": "{install}/logs"}]),
            "config: ": put("config", 0, "file", [{"path": "{install}/settings.toml"}]),
            **{
                f"exit_codes: {code} ": put("exit_codes", code, "A reason.")
                for code in ("3", "5", "9", "126", "139")
            },
        }
        for draft, manifest in DRAFTS.items():
            for line, change in broken.items():
                with self.subTest(draft, line=line):
                    changed = copy.deepcopy(manifest)
                    change(changed)
                    found = problems(self.package(draft, changed))
                    self.assertEqual(len(found), 1, found)
                    self.assertTrue(found[0].startswith(line), found[0])

    def test_a_key_that_the_game_did_not_save_fails(self) -> None:
        places = {
            "in_new": lambda m, key: m["config"][0]["new"].update({key: "1"}),
            "in_choice": lambda m, key: m["settings"][0]["choices"][0]["set"].update({key: "1"}),
            "in_slider": lambda m, key: next(s for s in m["settings"] if "slider" in s)[
                "slider"
            ].update(key=key),
        }
        for key, change in places.items():
            with self.subTest(key):
                changed = copy.deepcopy(DRAFTS["bustinout-windows"])
                change(changed, key)
                package = self.package("bustinout-windows", changed)
                self.assertEqual(
                    problems(package, SAVED), [f"settings: the game did not save the key {key}"]
                )

    def test_a_missing_or_misplaced_or_damaged_manifest_fails(self) -> None:
        for draft, manifest in DRAFTS.items():
            data = json.dumps(manifest).encode()
            files = layout(draft, data)
            place = next(name for name in files if name.endswith("recomplauncher.json"))
            without = {name: content for name, content in files.items() if name != place}
            for files, line in (
                (without, "recomplauncher.json: is not in the package"),
                (
                    {**without, "docs/recomplauncher.json": data},
                    "recomplauncher.json: lies at docs/",
                ),
                ({**without, place: data[:-1]}, "recomplauncher.json: is not JSON"),
                (
                    {**without, place: data.decode().encode("utf-16")},
                    "recomplauncher.json: is not JSON in UTF-8",
                ),
            ):
                with self.subTest(draft, line=line):
                    found = problems(pack(self.new_folder() / package_name(draft), files))
                    self.assertTrue(found[0].startswith(line), found[0])

    def test_a_manifest_with_a_utf_8_byte_order_mark_passes(self) -> None:
        data = json.dumps(DRAFTS["urbz-windows"]).encode("utf-8-sig")
        name = package_name("urbz-windows")
        package = pack(self.new_folder() / name, layout("urbz-windows", data))
        self.assertEqual(problems(package), [])

    def test_a_manifest_beside_the_folder_of_a_tarball_fails(self) -> None:
        manifest = json.dumps(DRAFTS["urbz-linux"]).encode()
        files = {"Urbz-linux-x64/Urbz": b"", "recomplauncher.json": manifest}
        found = problems(pack(self.new_folder() / package_name("urbz-linux"), files))
        line = "start.program: none of ['Urbz'] is beside recomplauncher.json, but at Urbz-linux-x64/Urbz"
        self.assertEqual(found, [line, line.replace("start", "prepare")])

    def test_a_package_that_the_launcher_may_not_take_fails(self) -> None:
        for other in ("SimsBustinOut-win64-mingw.zip", "SimsBustinOut-windows-x64.zip"):
            with self.subTest(other):
                package = self.package("bustinout-windows", DRAFTS["bustinout-windows"])
                package.with_name(other).touch()
                found = problems(package)
                self.assertEqual(len(found), 1, found)
                self.assertTrue(found[0].startswith("release file: for windows "), found[0])
                self.assertIn(other, found[0])

        package = self.package("urbz-linux", DRAFTS["urbz-linux"])
        package = package.rename(package.with_name("Urbz-arm64.tar.zst"))
        line = "release file: for linux the launcher takes no file"
        self.assertEqual(problems(package), [line])

    def test_the_command_ends_with_1_only_for_a_package_with_a_problem(self) -> None:
        good = self.package("bustinout-windows", DRAFTS["bustinout-windows"])
        bad = pack(self.new_folder() / "other.zip", {"SimsBustinOut.exe": b""})
        for package, code, line in ((good, 0, "PASS "), (bad, 1, "FAIL ")):
            command = [sys.executable, TOOLS / "check_file.py", package, "--settings", SAVED]
            done = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertEqual(done.returncode, code, done.stderr)
            self.assertTrue(done.stdout.startswith(line), done.stdout)


class ReleaseFile(unittest.TestCase):
    def test_the_cases_of_the_launcher(self) -> None:
        cases = json.loads((HERE / "release-file-cases.json").read_text("utf-8"))["cases"]
        self.assertTrue(cases)
        for case in cases:
            with self.subTest(case["name"]):
                self.assertEqual(
                    pick(case["files"], case["system"], case.get("pattern")), case["picks"]
                )

    def test_the_names_of_both_games(self) -> None:
        for game in EXE:
            windows, linux = package_name(f"{game}-windows"), package_name(f"{game}-linux")
            files = [linux, windows, "SHA256SUMS.txt"]
            for system, expected in (("windows", windows), ("linux", linux), ("macos", None)):
                with self.subTest(game, system=system):
                    self.assertEqual(pick(files, system), expected)


class StandInSite(InAFolder):
    def test_the_newer_of_two_tag_folders_is_the_latest_release(self) -> None:
        folder = self.new_folder()
        project = folder / "julian-perge__urbz-recomp"
        for tag, when in (("v0.6.0-jp.9", 1_000_000.3), ("v0.6.0-jp.10", 1_000_000.4)):
            (project / tag).mkdir(parents=True)
            (project / tag / "Urbz.zip").write_bytes(tag.encode())
            os.utime(project / tag, (when, when))
        entry = {"id": "urbz", "repo": "julian-perge/urbz-recomp"}
        (project / "entry.json").write_text(json.dumps(entry), "utf-8")

        command = [sys.executable, TOOLS / "standin_site.py", folder, "--port", "0"]
        site = subprocess.Popen(command, stdout=subprocess.PIPE, text=True)
        for cleanup in (site.stdout.close, site.wait, site.kill):
            self.addCleanup(cleanup)
        address = site.stdout.readline().strip()

        def get(url: str) -> bytes:
            with urllib.request.urlopen(url, timeout=10) as answer:
                return answer.read()

        latest = json.loads(get(f"{address}/api/gh.php?repo=julian-perge/urbz-recomp"))[0]
        self.assertEqual(latest["tag_name"], "v0.6.0-jp.10")
        self.assertEqual(get(latest["assets"][0]["browser_download_url"]), b"v0.6.0-jp.10")
        listed = json.loads(get(f"{address}/pc-catalog.json"))["apps"]
        self.assertEqual([app["tag"] for app in listed], ["v0.6.0-jp.10"])


if __name__ == "__main__":
    unittest.main()
