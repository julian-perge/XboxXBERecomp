#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main() -> None:
    with tempfile.TemporaryDirectory() as folder:
        build = Path(folder) / "Игра 日本"
        subprocess.run(
            ["cmake", "-S", HERE, "-B", build, "-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++"],
            check=True,
        )
        subprocess.run(["cmake", "--build", build, "--target", "plain", "utf8"], check=True)
        (build / "probe.txt").touch()
        plain = subprocess.run([build / "plain.exe"], cwd=build, check=False)
        if plain.returncode != 1:
            raise SystemExit(f"Expected plain.exe to reject the code page, got {plain.returncode}")
        subprocess.run([build / "utf8.exe"], cwd=build, check=True)


if __name__ == "__main__":
    main()
