#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Packs a macOS build of a game as an app that needs nothing of Homebrew or Apple's tools.

  uv run tools/macos/package_app.py out/build/macos-release --program MyGame --name "My Game" \
      --identifier io.github.me.my-game --version 1.0.0 --configs config \
      --compiler "$(uv run tools/macos/build_compiler.py)" --out out/package/macos

It writes <out>/<program>.app, in place of an older one, and prints its path:

  Contents/MacOS/<program>
  Contents/Frameworks/libMoltenVK.dylib   MoltenVK of Homebrew on this Mac
  Contents/Resources/compiler             the compiler folder of the build, clang, ld64.lld and
                                          libSystem.tbd
  Contents/Resources/licenses
  Contents/Info.plist

The app has an ad hoc signature, so a change in it breaks it. It holds no code of the game: the work
folder of the compiler stays out. The script makes no app when the compiler folder has a file too
few or too many, when a program needs a newer macOS than 12 or a library that macOS does not have,
or when MoltenVK has another version than the one below. It needs Apple's Command Line Tools and the
Homebrew package molten-vk.
"""

import argparse
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import NoReturn

SDK = Path(__file__).resolve().parents[2]
MACOS = "12.0"
MOLTENVK = "1.4.2"


def refuse(why: str) -> NoReturn:
    sys.exit(f"no app: {why}")


def run(*command: str | Path) -> str:
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    if done.returncode:
        refuse(f"{' '.join(map(str, command))} failed: {done.stderr.strip()}")
    return done.stdout


def compiler_files(program: str, configs: Path) -> set[str]:
    """Returns what cmake/XbeRecomp.cmake puts into the compiler folder of a macOS build."""
    freestanding = (SDK / "runtime" / "cpu" / "freestanding").iterdir()
    return {
        "xbe_recomp",
        "clang_compile.txt",
        "clang_link.txt",
        f"{program}_host.cpp",
        *(f"config/{path.name}" for path in configs.glob("*.toml")),
        *(f"include/cpu/{name}" for name in ("x86_binding.h", "x86_context.h", "x86_ops.h")),
        *(f"include/freestanding/{path.name}" for path in freestanding),
        *(path.relative_to(SDK).as_posix() for path in SDK.glob("xdk/*/layout.toml")),
    }


def check_files(compiler: Path, expected: set[str]) -> None:
    found = {
        path.relative_to(compiler).as_posix()
        for path in compiler.rglob("*")
        if not path.is_dir() and path.relative_to(compiler).parts[0] != "work"
    }
    problems = [f"{name} is missing" for name in sorted(expected - found)]
    problems += [f"{name} does not belong there" for name in sorted(found - expected)]
    if problems:
        refuse(f"{compiler}: {', '.join(problems)}")


def moltenvk() -> Path:
    """Returns the folder of Homebrew's MoltenVK."""
    folder = Path(run("brew", "--prefix", "molten-vk").strip()).resolve()
    # Homebrew names the folder after the version, with _1 for its own second build of it
    version = folder.name.partition("_")[0]
    if version != MOLTENVK:
        refuse(f"MoltenVK of Homebrew is {version} in {folder}, expected {MOLTENVK}")
    return folder


def check_program(path: Path) -> None:
    commands = run("otool", "-l", path)
    versions = re.findall(r"^ +minos (\S+)$", commands, re.MULTILINE)
    if not versions:
        refuse(f"{path.name} does not say which macOS it needs")
    for version in versions:
        if [int(part) for part in version.split(".")] > [int(part) for part in MACOS.split(".")]:
            refuse(f"{path.name} needs macOS {version}, expected {MACOS} at most")
    loads = re.findall(r"cmd LC_(?!ID_)\w+_DYLIB\n.*\n +name (.+) \(offset", commands)
    for library in loads:
        if not library.startswith(("/usr/lib/", "/System/Library/")):
            refuse(f"{path.name} loads {library}, which is not a library of macOS")


def copy(source: Path, target: Path) -> Path:
    if not source.is_file():
        refuse(f"{source} is missing")
    target.parent.mkdir(parents=True, exist_ok=True)
    # without the extended attributes, such as the mark of a download
    shutil.copyfile(source, target)
    shutil.copymode(source, target)
    return target


def make(app: Path, args: argparse.Namespace) -> None:
    contents = app / "Contents"
    compiler = contents / "Resources" / "compiler"
    licenses = contents / "Resources" / "licenses"
    expected = compiler_files(args.program, args.configs)
    check_files(args.build / "compiler", expected)
    for name in expected:
        copy(args.build / "compiler" / name, compiler / name)
    copy(SDK / "tools" / "macos" / "libSystem.tbd", compiler / "libSystem.tbd")
    copy(SDK / "THIRD_PARTY.txt", licenses / "THIRD_PARTY.txt")
    copy(SDK / "tools" / "LLVM-LICENSE.txt", licenses / "LLVM-LICENSE.txt")
    brewed = moltenvk()
    copy(brewed / "LICENSE", licenses / "MoltenVK-LICENSE.txt")
    vulkan = copy(
        brewed / "lib" / "libMoltenVK.dylib", contents / "Frameworks" / "libMoltenVK.dylib"
    )
    vulkan.chmod(0o755)
    run("install_name_tool", "-id", "@rpath/libMoltenVK.dylib", vulkan)
    clang = copy(args.compiler, compiler / "clang")
    (compiler / "ld64.lld").symlink_to("clang")
    program = copy(args.build / args.program, contents / "MacOS" / args.program)
    info = {
        "CFBundleExecutable": args.program,
        "CFBundleIdentifier": args.identifier,
        "CFBundleName": args.name,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": args.version,
        "CFBundleVersion": ".".join(re.findall(r"[0-9]+", args.version)),
        "LSApplicationCategoryType": "public.app-category.games",
        "LSMinimumSystemVersion": MACOS,
        "NSHighResolutionCapable": True,
    }
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    inside = (vulkan, clang, compiler / "xbe_recomp")
    for path in (*inside, program):
        check_program(path)
    # the signature of the app covers the signatures in it, so it comes last
    for path in (*inside, app):
        run("codesign", "--force", "--sign", "-", path)
    run("codesign", "--verify", "--deep", "--strict", app)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("build", type=Path, help="the build folder")
    parser.add_argument("--program", required=True, help="the file name of the executable")
    parser.add_argument("--name", required=True, help="the name that macOS shows")
    parser.add_argument("--identifier", required=True)
    parser.add_argument("--version", required=True, help="such as 0.1.0-jp.4, without a v")
    parser.add_argument("--configs", required=True, type=Path, help="config folder of the game")
    parser.add_argument("--compiler", required=True, type=Path, help="what build_compiler.py made")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if not re.match(r"[0-9]", args.version):
        parser.error(f"--version {args.version} does not start with a number")
    app = args.out / f"{args.program}.app"
    args.out.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(app, ignore_errors=True)
    with tempfile.TemporaryDirectory(dir=args.out) as folder:
        made = Path(folder) / app.name
        make(made, args)
        made.rename(app)
    print(app)


if __name__ == "__main__":
    main()
