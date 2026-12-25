#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "gpu"


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    host = OUT / ("host.exe" if os.name == "nt" else "host")
    gpu = REPO / "runtime" / "gpu"
    parts = ("pipeline_list", "shader_files", "shaders")
    sources = [HERE / "host.cpp", *(gpu / f"{name}.cpp" for name in parts)]
    flags = ["-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-I", REPO / "runtime"]
    subprocess.run(["clang++", *flags, *sources, "-o", host], check=True)
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        return subprocess.run([host, folder], check=False, timeout=10).returncode


if __name__ == "__main__":
    sys.exit(main())
