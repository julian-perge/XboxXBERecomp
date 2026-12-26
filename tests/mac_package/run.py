#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Packs a stand-in game with tools/macos/package_app.py and checks the app, on a Mac.

  uv run tests/mac_package/run.py

The programs, MoltenVK and the brew command are stand-ins that Apple's clang builds here, so it
needs no Homebrew, no game and no compiler of a release.
"""

import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable
from pathlib import Path

SDK = Path(__file__).resolve().parents[2]
PACK = SDK / "tools" / "macos" / "package_app.py"
BUILD_COMPILER = SDK / "tools" / "macos" / "build_compiler.py"
PROGRAMS = {
    "Contents/MacOS/Game",
    "Contents/Frameworks/libMoltenVK.dylib",
    "Contents/Resources/compiler/clang",
    "Contents/Resources/compiler/xbe_recomp",
}
APP = PROGRAMS | {
    "Contents/Info.plist",
    "Contents/Resources/compiler/Game_host.cpp",
    "Contents/Resources/compiler/clang_compile.txt",
    "Contents/Resources/compiler/clang_link.txt",
    "Contents/Resources/compiler/config/found.toml",
    "Contents/Resources/compiler/config/game.toml",
    "Contents/Resources/compiler/include/cpu/x86_binding.h",
    "Contents/Resources/compiler/include/cpu/x86_context.h",
    "Contents/Resources/compiler/include/cpu/x86_ops.h",
    "Contents/Resources/compiler/include/freestanding/cmath",
    "Contents/Resources/compiler/include/freestanding/cstdint",
    "Contents/Resources/compiler/include/freestanding/cstring",
    "Contents/Resources/compiler/include/freestanding/limits",
    "Contents/Resources/compiler/include/freestanding/type_traits",
    "Contents/Resources/compiler/ld64.lld",
    "Contents/Resources/compiler/libSystem.tbd",
    "Contents/Resources/compiler/xdk/4831/layout.toml",
    "Contents/Resources/compiler/xdk/5558/layout.toml",
    "Contents/Resources/compiler/xdk/5659/layout.toml",
    "Contents/Resources/compiler/xdk/5849/layout.toml",
    "Contents/Resources/licenses/LLVM-LICENSE.txt",
    "Contents/Resources/licenses/MoltenVK-LICENSE.txt",
    "Contents/Resources/licenses/THIRD_PARTY.txt",
    "Contents/_CodeSignature/CodeResources",
}
BREWED = "/opt/homebrew/opt/fake/lib/libfake.dylib"


def output(*command: str | Path) -> str:
    return subprocess.run(command, capture_output=True, text=True, check=True).stdout


def compile_program(path: Path, *flags: str | Path, macos: str = "12.0") -> None:
    """Builds a program that prints the name it was started with, or a library of the same code."""
    path.parent.mkdir(parents=True, exist_ok=True)
    source = b"#include <stdio.h>\nint main(int n, char** v) { return puts(v[0]) < 0; }\n"
    command: list[str | Path] = [
        "/usr/bin/clang",
        "-arch",
        "arm64",
        f"-mmacosx-version-min={macos}",
    ]
    command += [*flags, "-o", path, "-x", "c", "-"]
    subprocess.run(command, input=source, check=True)


class Mac:
    """A build folder, a finished compiler and a Homebrew with MoltenVK, all stand-ins."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.build = root / "build"
        self.compiler = self.build / "compiler"
        self.configs = root / "config"
        self.llvm = root / "llvm"
        self.cellar = root / "Cellar" / "molten-vk"
        self.out = root / "out"
        self.app = self.out / "Game.app"
        compile_program(self.build / "Game")
        compile_program(self.compiler / "xbe_recomp")
        compile_program(self.llvm)
        self.brew("1.4.2_1")
        self.put(self.compiler / "work" / "Game" / "x86_recomp.0.cpp")
        for name in ("game.toml", "found.toml"):
            self.put(self.configs / name)
        prefix = "Contents/Resources/compiler/"
        made = {"clang", "ld64.lld", "libSystem.tbd", "xbe_recomp"}
        for name in (path.removeprefix(prefix) for path in APP if path.startswith(prefix)):
            if name not in made:
                self.put(self.compiler / name)

    @staticmethod
    def put(path: Path, text: str = "text\n") -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def brew(self, version: str, *flags: str | Path, macos: str = "12.0") -> None:
        shutil.rmtree(self.cellar, ignore_errors=True)
        library = self.cellar / version / "lib" / "libMoltenVK.dylib"
        name = "-Wl,-install_name,/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib"
        compile_program(
            library, "-dynamiclib", name, "-Wl,-headerpad_max_install_names", *flags, macos=macos
        )
        library.chmod(0o444)  # as Homebrew does
        self.put(self.cellar / version / "LICENSE")
        command = self.root / "bin" / "brew"
        self.put(command, f"#!/bin/sh\necho '{self.cellar / version}'\n")
        command.chmod(0o755)

    def fake_library(self) -> Path:
        library = self.root / "libfake.dylib"
        compile_program(library, "-dynamiclib", f"-Wl,-install_name,{BREWED}")
        return library

    def pack(self) -> subprocess.CompletedProcess[str]:
        command = ["uv", "run", PACK, self.build, "--program", "Game", "--name", "The Game's Name"]
        command += ["--identifier", "io.github.test.game", "--version", "0.1.0-jp.4"]
        command += ["--configs", self.configs, "--compiler", self.llvm, "--out", self.out]
        env = os.environ | {"PATH": f"{self.root / 'bin'}:{os.environ['PATH']}"}
        return subprocess.run(command, capture_output=True, text=True, check=False, env=env)

    def app_files(self) -> set[str]:
        found = (path for path in self.app.rglob("*") if not path.is_dir())
        return {path.relative_to(self.app).as_posix() for path in found}


def packed(mac: Mac) -> list[str]:
    """Checks an app, and that a second run replaces it with an equal one."""
    failed = []

    def check(ok: bool, what: str) -> None:
        if not ok:
            failed.append(what)

    for turn in ("first", "second"):
        done = mac.pack()
        if done.returncode:
            return [f"{turn} run: {done.stderr.strip()}"]
        check(done.stdout.strip() == str(mac.app), f"{turn} run printed {done.stdout!r}")
        different = sorted(mac.app_files() ^ APP)
        check(not different, f"{turn} run: missing or too many: {different}")
        left = [path.name for path in mac.out.iterdir()]
        check(left == ["Game.app"], f"{turn} run left {left}")
        mac.put(mac.app / "Contents" / "old.txt")
    (mac.app / "Contents" / "old.txt").unlink()

    verify = ["codesign", "--verify", "--deep", "--strict", mac.app]
    check(subprocess.run(verify, check=False).returncode == 0, "the signature is not valid")
    for name in sorted(PROGRAMS):
        path = mac.app / name
        build = output("vtool", "-show-build", path)
        check(re.findall(r"minos (\S+)", build) == ["12.0"], f"{name} is built for {build}")
        libraries = output("otool", "-L", path).partition("\n")[2]
        check("/usr/lib/libSystem.B.dylib" in libraries, f"{name} loads {libraries}")
        check("homebrew" not in libraries, f"{name} loads {libraries}")
        signature = subprocess.run(["codesign", "--verify", "--strict", path], check=False)
        check(signature.returncode == 0, f"the signature of {name} is not valid")
    for name in ("Contents/MacOS/Game", "Contents/Resources/compiler/ld64.lld"):
        path = str(mac.app / name)
        check(output(path).strip() == path, f"{name} does not start")
    info = plistlib.loads((mac.app / "Contents" / "Info.plist").read_bytes())
    for key, value in (
        ("CFBundleExecutable", "Game"),
        ("CFBundleIdentifier", "io.github.test.game"),
        ("CFBundleName", "The Game's Name"),
        ("CFBundleShortVersionString", "0.1.0-jp.4"),
        ("LSMinimumSystemVersion", "12.0"),
    ):
        check(info.get(key) == value, f"{key} is {info.get(key)!r}")
    return failed


# What breaks the packing, and a part of the message.
REFUSED: list[tuple[str, Callable[[Mac], object], str]] = [
    ("no program", lambda mac: (mac.build / "Game").unlink(), "Game is missing"),
    ("no clang", lambda mac: mac.llvm.unlink(), "llvm is missing"),
    (
        "no config",
        lambda mac: (mac.compiler / "config" / "found.toml").unlink(),
        "config/found.toml is missing",
    ),
    (
        "no recompiler",
        lambda mac: (mac.compiler / "xbe_recomp").unlink(),
        "xbe_recomp is missing",
    ),
    (
        "a file too many",
        lambda mac: mac.put(mac.compiler / "x86_recomp.1.cpp"),
        "x86_recomp.1.cpp does not belong there",
    ),
    (
        "a program for macOS 13",
        lambda mac: compile_program(mac.build / "Game", macos="13.0"),
        "Game needs macOS 13.0",
    ),
    (
        "a compiler for macOS 12.3",
        lambda mac: compile_program(mac.llvm, macos="12.3"),
        "clang needs macOS 12.3",
    ),
    (
        "a recompiler with a library of Homebrew",
        lambda mac: compile_program(mac.compiler / "xbe_recomp", mac.fake_library()),
        f"xbe_recomp loads {BREWED}",
    ),
    ("another MoltenVK", lambda mac: mac.brew("1.4.1"), "MoltenVK of Homebrew is 1.4.1"),
    (
        "MoltenVK for macOS 27",
        lambda mac: mac.brew("1.4.2", macos="27.0"),
        "libMoltenVK.dylib needs macOS 27.0",
    ),
    (
        "MoltenVK with a library of Homebrew",
        lambda mac: mac.brew("1.4.2", mac.fake_library()),
        f"libMoltenVK.dylib loads {BREWED}",
    ),
]


def refused(mac: Mac, damage: Callable[[Mac], object], message: str) -> list[str]:
    """Checks that a run after the damage fails, says why and leaves no app, also no older one."""
    mac.put(mac.app / "Contents" / "old.txt")
    damage(mac)
    done = mac.pack()
    failed = []
    if done.returncode == 0 or message not in done.stderr:
        failed.append(f"exit code {done.returncode}, {done.stderr.strip()!r}")
    if left := [path.name for path in mac.out.iterdir()]:
        failed.append(f"left {left}")
    return failed


def wrong_source(root: Path) -> list[str]:
    """Checks that the compiler is not built from a download that is not LLVM's source."""
    curl = root / "bin" / "curl"
    Mac.put(curl, '#!/bin/sh\nwhile [ "$1" != -o ]; do shift; done\necho other > "$2"\n')
    curl.chmod(0o755)
    env = os.environ | {"XDG_CACHE_HOME": str(root), "PATH": f"{curl.parent}:{os.environ['PATH']}"}
    done = subprocess.run(
        ["uv", "run", BUILD_COMPILER], capture_output=True, text=True, check=False, env=env
    )
    if done.returncode == 0 or done.stdout or "has the SHA-256" not in done.stderr:
        return [f"exit code {done.returncode}, {done.stdout!r}, {done.stderr.strip()!r}"]
    left = [path.name for path in (root / "xbe-recomp").iterdir() if path.suffix != ".lock"]
    return [f"left {left}"] if left else []


def main() -> int:
    tests: list[tuple[str, Callable[[Path], list[str]]]] = [
        ("the app", lambda root: packed(Mac(root))),
        ("another source of the compiler", wrong_source),
    ]
    tests += [
        (name, lambda root, damage=damage, message=message: refused(Mac(root), damage, message))
        for name, damage, message in REFUSED
    ]
    bad = 0
    for name, test in tests:
        with tempfile.TemporaryDirectory() as folder:
            failed = test(Path(folder).resolve())
        bad += bool(failed)
        print("\n".join(f"FAIL {name}: {why}" for why in failed) or f"PASS {name}")
    print(f"{'FAIL' if bad else 'PASS'}: {len(tests)} cases, {bad} failed")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
