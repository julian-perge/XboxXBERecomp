#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "texcoords"


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    host = OUT / ("host.exe" if os.name == "nt" else "host")
    flags = ["-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-I", REPO / "runtime"]
    subprocess.run(["clang++", *flags, HERE / "host.cpp", "-o", host], check=True)
    return subprocess.run([host], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
