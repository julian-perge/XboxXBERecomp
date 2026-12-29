#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///

import os
import subprocess
import tempfile
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent.parent / "out" / "window"
HOST = OUT / ("host.exe" if os.name == "nt" else "host")


def main() -> None:
    subprocess.run(
        ["cmake", "-S", HERE, "-B", OUT, "-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++"],
        check=True,
    )
    subprocess.run(["cmake", "--build", OUT], check=True)
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "settings.toml"
        for launch in ("desktop", "bigpicture"):
            for mode in ("windowed", "fullscreen", "borderless"):
                path.write_text(f'display_mode = "{mode}"\nwidth = 851\nheight = 479\n')
                env = dict(os.environ, RECOMPLAUNCHER_MODE=launch)
                result = subprocess.check_output([HOST], cwd=folder, env=env, text=True)
                effective = "borderless" if launch == "bigpicture" else mode
                size = "desktop" if effective == "borderless" else "851x479"
                assert result.strip() == f"{effective} {size}", (launch, mode, result)
                saved = tomllib.loads(path.read_text())
                assert saved["display_mode"] == mode
                assert "render_percent" in saved


if __name__ == "__main__":
    main()
