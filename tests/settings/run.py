#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Check that RecompLauncher can replace a string saved by app::Save, and that the Speakers row offers
only what the game plays on this system, also with a settings file of an earlier release."""

import os
import re
import subprocess
import tempfile
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent.parent / "out" / "settings"
HOST = OUT / ("host.exe" if os.name == "nt" else "host")
SPEAKERS = (
    {0: "Automatic", 1: "Stereo", 2: "5.1 surround", 3: "Mono"}
    if os.name == "nt"
    else {0: "Stereo", 3: "Mono"}
)


def check_speakers(folder: Path) -> None:
    path = folder / "settings.toml"
    for saved in range(4):  # earlier releases offered all four on every system
        before = f'join_ip = "10.0.0.2"\naudio_output = {saved}\n'
        path.write_text(before)
        shown = subprocess.check_output([HOST, "speakers"], cwd=folder, text=True).splitlines()
        plays = saved if saved in SPEAKERS else 0
        choices = [f"{value} {label}" for value, label in SPEAKERS.items()]
        assert shown == [*choices, f"shows {SPEAKERS[plays]}, plays {plays}"], (saved, shown)
        if plays == saved:
            assert path.read_text() == before, path.read_text()
        else:
            # RecompLauncher shows the number in the file, and marks no choice when none has it.
            after = tomllib.loads(path.read_text())
            kept = (after["audio_output"], after["join_ip"])
            assert kept == (plays, "10.0.0.2"), (saved, after)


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
        check_speakers(Path(folder))


if __name__ == "__main__":
    main()
