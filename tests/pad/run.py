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
OUT = REPO / "out" / "pad"


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    host = OUT / ("host.exe" if os.name == "nt" else "host")
    configure = ["cmake", "-S", HERE, "-B", OUT, "-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++"]
    subprocess.run(configure, check=True)
    subprocess.run(["cmake", "--build", OUT, "--target", "host"], check=True)
    env = dict(os.environ, XBE_VIRTUAL_PAD="first.txt", XBE_VIRTUAL_PAD2="second.txt")
    return subprocess.run([host], cwd=OUT, env=env, check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
