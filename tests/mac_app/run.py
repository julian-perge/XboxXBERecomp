#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Checks which folders a game uses in a macOS app and outside one, and how its window opens.

  uv run tests/mac_app/run.py

It compiles the start of the runtime with a stand-in for the window (host.cpp). The recompiler and
the compiler are scripts that write what they were called with, so it needs no game and no compiler
of a release. The app, the discs and the home folder are made here.
"""

import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "title_image"))

from make_xbe import A8R8G8B8, title_image, xbe

HERE = Path(__file__).resolve().parent
OUT = HERE.parent.parent / "out" / "mac_app"
HOST = OUT / "Game"
LOADER = OUT / "libvulkan.dylib"
GAME = xbe(title_image(A8R8G8B8, 2, 2, struct.pack("<4I", 0x80102030, 0, 0, 0xFF405060)))
ICON = "icon 2x2 10203080 00000000 00000000 405060ff"
READY = "progress 1.000 Ready to play"
MISSING = "The compiler folder is missing files."
MISSING += " Extract the whole release again, then set the game up again."

RECOMP = """#!/bin/sh
echo code | tee "$3/x86_func_mapping.cpp" "$3/x86_recomp.0.cpp" > "$3/x86_recomp_shared.h"
"""
CLANG = """#!/bin/sh
call="$0 $*"
while [ "$1" != -o ]; do shift; done
echo "$call" > "$2"
"""


def build() -> None:
    sha1 = hashlib.sha1(GAME).hexdigest()
    tools = ["-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++", "-DCMAKE_BUILD_TYPE=Release"]
    subprocess.run(["cmake", "-S", HERE, "-B", OUT, *tools, f"-DGAME_SHA1={sha1}"], check=True)
    subprocess.run(["cmake", "--build", OUT], check=True)


def put(path: Path, text: str, mode: int = 0o644) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    path.chmod(mode)


def files(folder: Path) -> dict[str, bytes]:
    found = (path for path in folder.rglob("*") if path.is_file())
    return {str(path.relative_to(folder)): path.read_bytes() for path in found}


class Mac:
    """A folder with a home, a disc, Apple's tools, the game in an app and the game outside one."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.home = root / "home"
        self.app = root / "The Game.app"
        self.plain = root / "plain"
        self.lookalike = root / "Games" / "Contents" / "MacOS"
        self.checks = 0
        self.failed: list[str] = []
        put(root / "assets" / "sound.bin", "sound")
        (root / "assets" / "default.xbe").write_bytes(GAME)
        self.home.mkdir()
        contents = self.app / "Contents"
        for program, compiler in (
            (contents / "MacOS" / "Game", contents / "Resources" / "compiler"),
            (self.plain / "Game", self.plain / "compiler"),
            (self.lookalike / "Game", self.lookalike / "compiler"),
        ):
            program.parent.mkdir(parents=True)
            shutil.copy2(HOST, program)
            put(compiler / "xbe_recomp", RECOMP, 0o755)
            put(compiler / "config" / "game.toml", '[xbe]\npath = "default.xbe"\npartitions = 1\n')
            for name in (
                "clang_compile.txt",
                "clang_link.txt",
                "Game_host.cpp",
                "xdk/1/layout.toml",
            ):
                put(compiler / name, name)
        for name in ("clang", "ld64.lld"):
            put(contents / "Resources" / "compiler" / name, CLANG, 0o755)
        put(contents / "Resources" / "compiler" / "libSystem.tbd", "stub")
        put(contents / "Frameworks" / "libMoltenVK.dylib", "MoltenVK")
        self.apple = root / "apple"
        for name in ("clang++", "ld"):
            put(self.apple / "usr" / "bin" / name, CLANG, 0o755)
        put(self.apple / "SDKs" / "MacOSX.sdk" / "usr" / "lib" / "libSystem.tbd", "Apple's")

    def check(self, ok: bool, what: str) -> None:
        self.checks += 1
        if not ok:
            self.failed.append(what)

    def run(
        self, program: Path, *args: str | Path, **variables: str | Path
    ) -> tuple[int, list[str]]:
        env = {k: v for k, v in os.environ.items() if not k.startswith(("XBE_", "RECOMPLAUNCHER_"))}
        env |= {"HOME": self.home, "XBE_DEVELOPER_DIR": self.apple} | variables
        done = subprocess.run(
            [program, *args],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            check=False,
            cwd=self.root,
            env=env,
            timeout=30,
        )
        return done.returncode, done.stdout.decode().splitlines()


class Folders(NamedTuple):
    """Where a start keeps the game code, its data and its unfinished work, and what it runs."""

    code: Path
    data: Path
    work: Path
    clang: Path
    vulkan: Path


def starts(
    mac: Mac, name: str, program: Path, use: Folders, *args: str | Path, **variables: str | Path
) -> str:
    """Checks what a setup and a start use and write. Returns the command that linked the code."""
    before = files(mac.root)
    game = ["--game", mac.root / "assets", *args]
    status, lines = mac.run(program, "--prepare", *game, **variables)
    mac.check(status == 0 and READY in lines, f"{name}: the setup gave {status}, {lines}")
    status, lines = mac.run(program, *game, **variables)
    library = use.code / "Game.dylib"
    mac.check(status == 0, f"{name}: the start ended with {status}")
    mac.check(f"library {library}" in lines, f"{name}: no library {library} in {lines}")
    mac.check(f"vulkan {use.vulkan}" in lines, f"{name}: no Vulkan library {use.vulkan} in {lines}")
    mac.check(
        lines[-2:] == ["window shown", "window raised"],
        f"{name}: the window was not raised: {lines}",
    )
    mac.check(ICON in lines, f"{name}: no {ICON} in {lines}")
    mac.check("preset Recommended" in lines, f"{name}: no preset in {lines}")
    mac.check("preset Steam Deck" not in lines, f"{name}: a Mac gets the preset Steam Deck")

    after = files(mac.root)
    changed = sorted(path for path in before if after.get(path) != before[path])
    mac.check(not changed, f"{name}: changed or deleted: {changed}")
    new = after.keys() - before.keys()
    own = [use.code / "Game.dylib", use.code / "Game_built.txt", use.data / "settings.toml"]
    own += [use.data / "logs", use.work / "Game"]
    strays = sorted(
        path for path in new if not any((mac.root / path).is_relative_to(o) for o in own)
    )
    mac.check(not strays, f"{name}: files in other folders: {strays}")
    for path in (use.data / "logs" / "test.log", use.work / "Game" / "x86_recomp.0.o"):
        mac.check(str(path.relative_to(mac.root)) in new, f"{name}: {path} is not there")
    link = library.read_text() if library.exists() else ""
    mac.check(link.startswith(f"{use.clang} "), f"{name}: the link was {link!r}")
    return link


def in_an_app(mac: Mac) -> None:
    contents = mac.app / "Contents"
    compiler = contents / "Resources" / "compiler"
    support = mac.home / "Library" / "Application Support" / "Game"
    given, named, unused = (mac.root / name for name in ("given", "named", "unused"))
    for name, data, args, variables in (
        ("app", support, [], {}),
        ("app with the variable", given, [], {"RECOMPLAUNCHER_DATA": given}),
        ("app with --data", named, ["--data", named], {"RECOMPLAUNCHER_DATA": unused}),
    ):
        folders = (data / "build", data, data / "cache" / "work")
        use = Folders(*folders, compiler / "clang", contents / "Frameworks" / "libMoltenVK.dylib")
        link = starts(mac, name, contents / "MacOS" / "Game", use, *args, **variables)
        for part in (f"--ld-path={compiler / 'ld64.lld'}", str(compiler / "libSystem.tbd")):
            mac.check(part in link, f"{name}: no {part} in the link {link!r}")


def outside_an_app(mac: Mac) -> None:
    program, given = mac.plain / "Game", mac.root / "given"
    tools = (mac.apple / "usr" / "bin" / "clang++", LOADER)
    for name, folder in (("plain", mac.plain), ("plain, in Contents/MacOS", mac.lookalike)):
        use = Folders(folder, folder, folder / "compiler" / "work", *tools)
        starts(mac, name, folder / "Game", use)
    use = Folders(given / "build", given, given / "cache" / "work", *tools)
    starts(mac, "plain with the variable", program, use, RECOMPLAUNCHER_DATA=given)


def delete_box(mac: Mac) -> None:
    before = files(mac.app)
    status, lines = mac.run(mac.app / "Contents" / "MacOS" / "Game")
    mac.check(status == 0 and len(lines) > 1, f"app, first start: {status}, {lines}")
    mac.check(files(mac.app) == before, "app: Space at the progress window changed the app")
    status, lines = mac.run(mac.plain / "Game")
    mac.check(status == 0 and len(lines) > 1, f"plain, first start: {status}, {lines}")
    mac.check(not (mac.plain / "compiler").exists(), "plain: Space did not delete the compiler")


def broken_app(mac: Mac) -> None:
    """The app does not fall back to Apple's tools, and does not ask for them."""
    (mac.app / "Contents" / "Resources" / "compiler" / "ld64.lld").unlink()
    program = mac.app / "Contents" / "MacOS" / "Game"
    status, lines = mac.run(program, "--prepare", "--game", mac.root / "assets")
    mac.check((status, lines[-1:]) == (4, [MISSING]), f"app without its linker: {status}, {lines}")


def main() -> int:
    build()
    checks, failed = 0, []
    for group in (in_an_app, outside_an_app, delete_box, broken_app):
        with tempfile.TemporaryDirectory(dir=OUT) as folder:
            mac = Mac(Path(folder))
            group(mac)
        checks += mac.checks
        failed += mac.failed
    result = f"{'FAIL' if failed else 'PASS'}: {checks} checks, {len(failed)} failed"
    print("\n".join([*(f"FAIL {why}" for why in failed), result]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
