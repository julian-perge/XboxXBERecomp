#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Builds the compiler of the macOS package, one program that is both clang and ld64.lld.

  compiler=$(uv run tools/macos/build_compiler.py)

LLVM offers no macOS download of the version in the Linux package, so this builds it from LLVM's
source. The program runs on Apple silicon with macOS 12 and later. It needs Apple's Command Line
Tools, cmake, ninja, 4 GB of free disk space and about 10 minutes.

The program stays in ~/.cache/xbe-recomp ($XDG_CACHE_HOME/xbe-recomp when that is set), and the next
run only prints its path. Another version of LLVM or other options below make another program. The
path is the only line on stdout. CMAKE_BUILD_PARALLEL_LEVEL limits the number of jobs.
"""

import fcntl
import hashlib
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

LINUX_COMPILER = Path(__file__).resolve().parents[2] / "cmake" / "XbeLinuxCompiler.cmake"
SOURCE_SHA256 = "dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c"
SOURCE_FOLDERS = ("llvm", "clang", "lld", "cmake", "third-party", "libunwind", "libc")
OPTIONS = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_C_COMPILER=/usr/bin/clang",
    "-DCMAKE_CXX_COMPILER=/usr/bin/clang++",
    "-DCMAKE_OSX_ARCHITECTURES=arm64",
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=12.0",
    "-DLLVM_ENABLE_PROJECTS=clang;lld",
    "-DLLVM_TARGETS_TO_BUILD=AArch64",
    "-DLLVM_DEFAULT_TARGET_TRIPLE=arm64-apple-darwin",
    "-DLLVM_TOOL_LLVM_DRIVER_BUILD=ON",
    # no library of Homebrew
    "-DLLVM_ENABLE_ZLIB=OFF",
    "-DLLVM_ENABLE_ZSTD=OFF",
    "-DLLVM_ENABLE_LIBXML2=OFF",
    "-DLLVM_ENABLE_LIBEDIT=OFF",
    "-DLLVM_ENABLE_CURL=OFF",
    # no part that only a developer needs
    "-DLLVM_ENABLE_PLUGINS=OFF",
    "-DLLVM_ENABLE_ASSERTIONS=OFF",
    "-DLLVM_INCLUDE_TESTS=OFF",
    "-DLLVM_INCLUDE_BENCHMARKS=OFF",
    "-DLLVM_INCLUDE_EXAMPLES=OFF",
    "-DLLVM_INCLUDE_DOCS=OFF",
    "-DLLVM_APPEND_VC_REV=OFF",
    "-DCLANG_INCLUDE_TESTS=OFF",
    "-DCLANG_INCLUDE_DOCS=OFF",
    "-DCLANG_ENABLE_STATIC_ANALYZER=OFF",
    "-DCLANG_ENABLE_OBJC_REWRITER=OFF",
    "-DCLANG_PLUGIN_SUPPORT=OFF",
]


def run(*command: str | Path) -> None:
    code = subprocess.run(command, stdout=sys.stderr, check=False).returncode
    if code:
        sys.exit(f"{command[0]} failed with exit code {code}")


def get_source(version: str, archive: Path) -> None:
    if not archive.exists():
        part = archive.with_name(f"{archive.name}.part")
        release = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{version}"
        run("curl", "-fL", "--retry", "3", "-o", part, f"{release}/{archive.name}")
        part.rename(archive)
    with archive.open("rb") as file:
        sha256 = hashlib.file_digest(file, "sha256").hexdigest()
    if sha256 != SOURCE_SHA256:
        archive.unlink()
        sys.exit(f"{archive.name} has the SHA-256 {sha256}, expected {SOURCE_SHA256}. Deleted it.")


def build(archive: Path, work: Path) -> Path:
    """Unpacks the source into a new folder, builds it there and returns the program."""
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir()
    top = archive.name.removesuffix(".tar.xz")
    folders = [f"{top}/{name}" for name in SOURCE_FOLDERS]
    run("/usr/bin/tar", "-xf", archive, "-C", work, "--strip-components=1", *folders)
    # the program would also hold every other tool of LLVM that can be a part of it
    other_tools = [
        f"-DLLVM_TOOL_{path.parent.name.upper().replace('-', '_')}_BUILD=OFF"
        for path in sorted((work / "llvm" / "tools").glob("*/CMakeLists.txt"))
        if "GENERATE_DRIVER" in path.read_text(encoding="utf-8")
    ]
    out = work / "build"
    run("cmake", "-G", "Ninja", "-S", work / "llvm", "-B", out, *OPTIONS, *other_tools)
    run("cmake", "--build", out, "--target", "llvm-driver")
    return out / "bin" / "llvm"


def main() -> None:
    if len(sys.argv) > 1:
        sys.exit(__doc__)
    found = re.search(r"set\(XBE_LLVM_LINUX_VERSION (\S+)\)", LINUX_COMPILER.read_text("utf-8"))
    if not found:
        sys.exit(f"{LINUX_COMPILER} names no version of LLVM")
    version = found[1]
    cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "xbe-recomp"
    recipe = hashlib.sha256("\n".join([SOURCE_SHA256, *OPTIONS]).encode()).hexdigest()[:8]
    program = cache / f"LLVM-{version}-macOS-ARM64-{recipe}"
    cache.mkdir(parents=True, exist_ok=True)
    # a second run at the same time waits here, and then finds the finished program
    with (cache / f"{program.name}.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not program.exists():
            archive = cache / f"llvm-project-{version}.src.tar.xz"
            work = cache / f"{program.name}.tmp"
            get_source(version, archive)
            build(archive, work).rename(program)
            shutil.rmtree(work)
            archive.unlink()
    print(program)


if __name__ == "__main__":
    main()
