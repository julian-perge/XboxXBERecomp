#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# ///
"""Add the indirect-call targets that a run trapped on to [functions] of an image's config.

The runtime writes one line per trap on an unknown indirect call to icall-misses.txt beside its log:
"<target> <return address>". This script adds each target that lies in a code section of the image and that
[functions] does not list yet. Run it from the game repo, then rebuild:

    uv run sdk/tools/recomp/icall_misses.py config/game.toml out/build/macos-release/logs/icall-misses.txt
"""

import argparse
import struct
import sys
import tomllib
from pathlib import Path


def code_ranges(xbe: Path, names: list[str]) -> list[tuple[int, int]]:
    data = xbe.read_bytes()

    def u32(offset: int) -> int:
        return struct.unpack_from("<I", data, offset)[0]

    base = u32(0x104)
    ranges: list[tuple[int, int]] = []
    for i in range(u32(0x11C)):
        header = u32(0x120) - base + i * 56
        va, size = struct.unpack_from("<II", data, header + 4)
        name_at = u32(header + 20) - base
        name = data[name_at : data.index(b"\0", name_at)].decode("ascii")
        if name in names:
            ranges.append((va, va + size))
    return ranges


def read_misses(path: Path) -> list[tuple[int, int]]:
    misses: list[tuple[int, int]] = []
    for line in path.read_text().splitlines():
        if fields := line.split():
            misses.append((int(fields[0], 0), int(fields[1], 0)))
    return misses


def add_functions(text: str, lines: list[str]) -> str:
    rows = text.splitlines(keepends=True)
    start = next((i for i, row in enumerate(rows) if row.split("#")[0].strip() == "[functions]"), None)
    if start is None:
        return text.rstrip("\n") + "\n\n[functions]\n" + "".join(lines)
    at = start + 1
    for i in range(start + 1, len(rows)):
        row = rows[i].strip()
        if row.startswith("["):
            break
        if row and not row.startswith("#"):
            at = i + 1
    return "".join(rows[:at] + lines + rows[at:])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("config", type=Path, help="the image's config, such as config/game.toml")
    parser.add_argument("misses", type=Path, help="icall-misses.txt from the log folder")
    args = parser.parse_args()

    text = args.config.read_text()
    config = tomllib.loads(text)
    root = args.config.resolve().parent.parent
    ranges = code_ranges(root / config["xbe"]["path"], config["xbe"]["code_sections"])
    known = {int(address, 0) for address in config.get("functions", {})}

    lines: list[str] = []
    for target, ret in read_misses(args.misses):
        if target in known:
            continue
        if not any(lo <= target < hi for lo, hi in ranges):
            print(f"skipped 0x{target:X} (called from 0x{ret:X}): not in a code section")
            continue
        known.add(target)
        lines.append(f'"0x{target:X}" = ""  # indirect call from 0x{ret:X}\n')
        print(f"added 0x{target:X} (called from 0x{ret:X})")

    if lines:
        args.config.write_text(add_functions(text, lines))
    else:
        print("nothing to add")
    return 0


if __name__ == "__main__":
    sys.exit(main())
