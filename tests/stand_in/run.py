#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
GPU = REPO / "runtime" / "gpu"
ORACLE = REPO / "tests" / "shader_oracle"
REFERENCE = ORACLE / "third_party" / "xboxrecomp" / "src" / "kernel"
DEFAULT_DUMPS = Path.home() / ".local" / "share" / "xbe-shader-oracle" / "dumps"
OUT = REPO / "out" / "stand_in"
BREW_PACKAGES = ("glslang", "molten-vk", "vulkan-loader")
UNDER_TEST = ("shaders", "spirv", "stand_in", "vertex", "backend_common")
TEST = ("test", "gpu", "stubs")
CXX_FLAGS = ["-std=c++20", "-O1", "-g", "-fno-strict-aliasing", "-DNDEBUG"]
C_FLAGS = ["-O2", "-w", "-ffp-contract=off"]
LIBRARIES = ["-lvulkan", "-lglslang", "-lglslang-default-resource-limits"]

# The NV_vertex_program1_1 specification clamps RCC to 2^64, written there as 1.84467e+019:
# https://registry.khronos.org/OpenGL/extensions/NV/NV_vertex_program1_1.txt
REFERENCE_CORRECTION = ("1.884467e19f", "1.84467e19f")


def die(message):
    sys.exit(f"stand-in test: {message}")


def sh(command):
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        die(f"command failed with exit code {result.returncode}: {' '.join(map(str, command))}")
    return result.stdout


def homebrew():
    for tool in ("brew", "clang", "clang++"):
        if not shutil.which(tool):
            die(f"{tool} is not on PATH")
    prefix = Path(sh(["brew", "--prefix"]).strip())
    missing = [name for name in BREW_PACKAGES if not (prefix / "opt" / name).exists()]
    if missing:
        die(f"Homebrew packages are missing: brew install {' '.join(missing)}")
    return prefix


def vulkan_headers():
    """The headers that the game is built with: those of Homebrew no longer have
    VK_KHR_portability_subset, which MoltenVK needs."""
    cmake = (REPO / "cmake" / "XbeRecomp.cmake").read_text(encoding="utf-8")
    pin = re.search(r"GIT_REPOSITORY (\S+/Vulkan-Headers\.git) GIT_TAG ([^\s)]+)", cmake)
    if not pin:
        die("cmake/XbeRecomp.cmake no longer pins Vulkan-Headers by GIT_REPOSITORY and GIT_TAG")
    url, tag = pin.groups()
    folder = OUT / f"vulkan-headers-{tag}"
    if not folder.exists():
        partial = OUT / "vulkan-headers-partial"
        shutil.rmtree(partial, ignore_errors=True)
        quiet = ["-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1"]
        sh(["git", *quiet, "--branch", tag, url, partial])
        partial.rename(folder)
    return folder / "include"


def corrected_reference(stage):
    wrong, right = REFERENCE_CORRECTION
    text = (REFERENCE / "nv2a_vsh_interp.c").read_text(encoding="utf-8")
    if wrong not in text:
        die(f"nv2a_vsh_interp.c no longer holds {wrong}: remove REFERENCE_CORRECTION")
    source = stage / "nv2a_vsh_interp.c"
    source.write_text(text.replace(wrong, right), encoding="utf-8")
    return source


def build_host(jobs):
    prefix = homebrew()
    stage = OUT / "build"
    stage.mkdir(parents=True, exist_ok=True)
    includes = ["-I", REPO / "runtime", "-I", REFERENCE, "-I", vulkan_headers()]
    includes += ["-I", prefix / "include"]
    sources = [(corrected_reference(stage), "clang", C_FLAGS)]
    sources += [(GPU / f"{name}.cpp", "clang++", CXX_FLAGS) for name in UNDER_TEST]
    sources += [(HERE / f"{name}.cpp", "clang++", CXX_FLAGS) for name in TEST]

    def compile_one(job):
        source, compiler, flags = job
        obj = stage / f"{source.name}.o"
        sh([compiler, *flags, *includes, "-c", source, "-o", obj])
        return obj

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    host = stage / "stand-in-test"
    libraries = prefix / "lib"
    link = ["-Wl,-dead_strip", "-L", libraries, *LIBRARIES, f"-Wl,-rpath,{libraries}"]
    sh(["clang++", *objects, *link, "-o", host])
    return host


def main():
    parser = argparse.ArgumentParser(
        description="Compare the stand-in shaders with the generated shaders on a Vulkan device."
    )
    parser.add_argument(
        "--dumps", type=Path, default=Path(os.environ.get("XBE_SHADER_DUMPS", DEFAULT_DUMPS))
    )
    parser.add_argument("--only", metavar="TEXT", default="")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--show", type=int, default=3)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--timeout", metavar="SECONDS", type=int, default=600)
    args = parser.parse_args()

    if sys.platform != "darwin":
        die("the build finds Vulkan and glslang in Homebrew, so it needs macOS")
    host = build_host(args.jobs)
    failures = OUT / "failures"
    shutil.rmtree(failures, ignore_errors=True)
    failures.mkdir()
    dumps = args.dumps.resolve()
    found = sum(1 for _ in dumps.rglob("*.state"))
    where = f"from {dumps}" if found else f"NONE: {dumps} holds no .state file"
    print(f"stand-in test: dumped states {found} {where}", flush=True)
    options = {"--cases": ORACLE / "cases", "--dumps": dumps, "--only": args.only}
    options |= {"--seed": args.seed, "--show": args.show}
    command = [host, *(str(word) for option in options.items() for word in option)]
    try:
        result = subprocess.run(command, cwd=failures, check=False, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        print(f"FAIL: the test did not end in {args.timeout} seconds")
        sys.exit(1)
    if result.returncode not in (0, 1):
        print(f"FAIL: the test stopped with exit code {result.returncode}")
    sys.exit(1 if result.returncode else 0)


if __name__ == "__main__":
    main()
