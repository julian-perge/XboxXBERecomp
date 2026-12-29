#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Checks how a start ends that finds no disc or another release, with and without --game.

  uv run tests/exit_codes/run.py

It compiles message.cpp and the disc check of the runtime with a message box that counts its calls
(host.cpp), so it opens no window and needs no game and no SDL. The discs are folders made here.
"""

import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "exit_codes"
HOST = OUT / ("host.exe" if os.name == "nt" else "host")
GAME = b"the game"
NO_DISC, OTHER_RELEASE = 20, 21


def build() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "image_symbols.h").write_text('#define IMAGE_XBE "default.xbe"\n')
    runtime = REPO / "runtime"
    sources = [HERE / "host.cpp", runtime / "app" / "game_files.cpp"]
    sources += [runtime / "kernel" / "disc.cpp", runtime / "kernel" / "crypto.cpp"]
    sources += [runtime / "core" / "log.cpp", runtime / "core" / "host.cpp"]
    flags = ["-std=c++20", "-O1", "-g", "-DNDEBUG", "-Wall", "-Wextra"]
    flags += ["-I", runtime, "-I", OUT, "-I", HERE]
    flags += [f'-DGAME_SHA1="{hashlib.sha1(GAME).hexdigest()}"']
    subprocess.run(["clang++", *flags, *sources, "-o", HOST], check=True)


def starts(root: Path) -> list[tuple[str, Path, list[str | Path], int, str, str]]:
    """Name, current folder, arguments, exit code, output and a part of the log of each start."""
    # Without --game, the start looks in the folder assets below the current folder.
    for name, xbe in {"game": GAME, "other": b"another release", "empty": None}.items():
        (root / name / "assets").mkdir(parents=True)
        if xbe:
            (root / name / "assets" / "default.xbe").write_bytes(xbe)
    (root / "text.iso").write_text("no disc image")
    game, other, empty = (root / name / "assets" for name in ("game", "other", "empty"))
    refused = "The game cannot start from"
    return [
        ("the game", root, ["--game", game], 0, "boxes 0", ""),
        ("a missing file", root, ["--game", root / "gone.iso"], NO_DISC, "boxes 0", refused),
        ("a text file", root, ["--game", root / "text.iso"], NO_DISC, "boxes 0", refused),
        ("an empty folder", root, ["--game", empty], NO_DISC, "boxes 0", refused),
        ("another release", root, ["--game", other], OTHER_RELEASE, "boxes 0", refused),
        (
            "questions",
            root,
            ["--game", game, "--ask"],
            0,
            "stop 1, start anyway 0, boxes 0",
            "",
        ),
        ("the game in assets", game.parent, [], 0, "boxes 0", ""),
        ("nothing in assets", empty.parent, [], NO_DISC, "boxes 1", "No game in assets."),
        ("another release in assets", other.parent, [], OTHER_RELEASE, "boxes 1", "not started"),
        ("questions without --game", root, ["--ask"], 0, "stop 0, start anyway 0, boxes 2", ""),
    ]


def main() -> int:
    build()
    env = {k: v for k, v in os.environ.items() if k != "XBE_SKIP_LAUNCHER"}
    failed = []
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        cases = starts(Path(folder))
        for name, cwd, args, code, said, logged in cases:
            done = subprocess.run(
                [HOST, *args], capture_output=True, check=False, cwd=cwd, env=env, timeout=30
            )
            out, log = done.stdout.decode().strip(), done.stderr.decode()
            if done.returncode != code:
                failed.append(f"{name}: exit code {done.returncode}, not {code}")
            if out != said:
                failed.append(f"{name}: {out!r}, not {said!r}")
            if logged not in log:
                failed.append(f"{name}: the log has no {logged!r}: {log!r}")
    result = f"{'FAIL' if failed else 'PASS'}: {len(cases)} starts, {len(failed)} wrong results"
    print("\n".join([*(f"FAIL {why}" for why in failed), result]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
