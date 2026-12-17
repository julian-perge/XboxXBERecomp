#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Fails when the source breaks a rule of AGENTS.md that a search can find.

  uv run tests/rules/run.py [--root DIR]

--root checks another checkout.
"""

import argparse
import re
import sys
from pathlib import Path
from typing import NamedTuple

REPO = Path(__file__).resolve().parent.parent.parent
SOURCE_SUFFIXES = {".cpp", ".h"}


class Ban(NamedTuple):
    pattern: re.Pattern
    owner: str
    use: str


BANS = [
    Ban(
        re.compile(
            r"\b(?:MessageBox(?:Ex|Indirect)?[AW]?|TaskDialog\w*|SDL_Show(?:Simple)?MessageBox)\s*\("
        ),
        "runtime/app/message.cpp",
        "call app::ShowError or app::Ask of app/message.h, because a box of its own hangs an"
        " unattended start",
    ),
]


def banned_calls(root: Path) -> list[str]:
    found = []
    for path in sorted((root / "runtime").rglob("*")):
        name = path.relative_to(root).as_posix()
        if path.suffix not in SOURCE_SUFFIXES:
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            found += [
                f"{name}:{number}: {match.group().rstrip('( ')} belongs in {ban.owner}: {ban.use}"
                for ban in BANS
                if name != ban.owner and (match := ban.pattern.search(line))
            ]
    return found


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--root", type=Path, default=REPO)
    args = parser.parse_args()
    found = banned_calls(args.root)
    print("\n".join([*found, f"FAIL: {len(found)} broken rules" if found else "PASS"]))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
