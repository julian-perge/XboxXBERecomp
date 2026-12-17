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
OUT = REPO / "out" / "files"


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    host = OUT / ("host.exe" if os.name == "nt" else "host")
    kernel = REPO / "runtime" / "kernel"
    sources = [HERE / "host.cpp", kernel / "files.cpp", kernel / "disc.cpp"]
    flags = ["-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-I", REPO / "runtime"]
    subprocess.run(["clang++", *flags, *sources, "-o", host], check=True)
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        return subprocess.run([host, folder], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
