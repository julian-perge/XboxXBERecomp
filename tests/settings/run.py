#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Check that RecompLauncher can replace a string saved by app::Save."""

import os
import re
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent.parent / "out" / "settings"
HOST = OUT / ("host.exe" if os.name == "nt" else "host")


def main() -> None:
    subprocess.run(
        ["cmake", "-S", HERE, "-B", OUT, "-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++"],
        check=True,
    )
    subprocess.run(["cmake", "--build", OUT], check=True)
    keys = ["disc", "path", "title", "label"]
    values = ["Xbox Games", r"C:\Games", "Bustin' Out", 'A "quote"']
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run(
            [HOST, "save", *keys], cwd=folder, input="\n".join(values), text=True, check=True
        )
        path = Path(folder) / "settings.toml"
        saved = path.read_text()
        for line in saved.splitlines():
            assert line.split("=", 1)[1].strip().startswith('"'), line
        loaded = subprocess.check_output([HOST, "load", *keys], cwd=folder, text=True)
        assert loaded.splitlines() == values, loaded

        # RecompLauncher 0.95.0-beta.2, profile.rs key_line for TOML.
        line = r'^(\s*disc\s*=\s*)((?:"[^"]*"|[^#\s])*)(.*)$'
        path.write_text(re.sub(line, r'\1"New Folder"\3', saved, flags=re.MULTILINE))
        loaded = subprocess.check_output([HOST, "load", *keys], cwd=folder, text=True)
        assert loaded.splitlines() == ["New Folder", *values[1:]], loaded


if __name__ == "__main__":
    main()
