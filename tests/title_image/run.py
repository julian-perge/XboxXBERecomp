#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from make_xbe import A8R8G8B8, DXT1, DXT3, DXT5, X8R8G8B8, title_image, xbe

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parents[1] / "runtime"

RED, GREEN, BLUE, WHITE = 0xF800, 0x07E0, 0x001F, 0xFFFF
EACH_COLOR_IN_A_ROW = b"\xe4" * 4
FIRST_COLOR = bytes(4)
ALPHA_0_TO_15 = bytes.fromhex("1032547698badcfe")
EACH_ALPHA_TWICE = bytes.fromhex("88c6fa88c6fa")


def colors(first: int, second: int, indices: bytes) -> bytes:
    return struct.pack("<HH", first, second) + indices


FOUR_COLORS = "ff0000ff 0000ffff aa0055ff 5500aaff"
THREE_COLORS = "0000ffff ff0000ff 7f007fff 00000000"
GREEN_BY_ALPHA = " ".join(f"00ff00{alpha * 17:02x}" for alpha in range(16))
FALLING = "ffffffff ffffff00 ffffffda ffffffb6 ffffff91 ffffff6d ffffff48 ffffff24"
RISING = "ffffff00 ffffffff ffffff33 ffffff66 ffffff99 ffffffcc ffffff00 ffffffff"

DXT1_BLOCKS = colors(RED, BLUE, EACH_COLOR_IN_A_ROW) + colors(BLUE, RED, EACH_COLOR_IN_A_ROW)
DXT3_BLOCK = ALPHA_0_TO_15 + colors(GREEN, 0, FIRST_COLOR)
DXT5_BLOCKS = b"\xff\x00" + EACH_ALPHA_TWICE + colors(WHITE, 0, FIRST_COLOR)
DXT5_BLOCKS += b"\x00\xff" + EACH_ALPHA_TWICE + colors(WHITE, 0, FIRST_COLOR)
SWIZZLED = struct.pack("<8I", *(0x80102000 + n for n in range(8)))
UNSWIZZLED = "102000 102001 102004 102005 102002 102003 102006 102007"


def rgba(pixels: str, alpha: str) -> str:
    return " ".join(pixel + alpha for pixel in pixels.split())


FALLING_ROWS, RISING_ROWS = (
    [" ".join(row.split()[at : at + 4]) for at in (0, 4)] for row in (FALLING, RISING)
)
DXT5_ROWS = [f"{a} {b}" for a, b in zip(FALLING_ROWS, RISING_ROWS, strict=True)]

WHOLE = title_image(DXT1, 8, 4, DXT1_BLOCKS)
CASES: dict[str, tuple[bytes, str]] = {
    "DXT1": (xbe(WHOLE), "8x4 " + f"{FOUR_COLORS} {THREE_COLORS} " * 4),
    "DXT3": (xbe(title_image(DXT3, 4, 4, DXT3_BLOCK)), f"4x4 {GREEN_BY_ALPHA}"),
    "DXT5": (xbe(title_image(DXT5, 8, 4, DXT5_BLOCKS)), f"8x4 {' '.join(DXT5_ROWS * 2)}"),
    "A8R8G8B8": (
        xbe(title_image(A8R8G8B8, 4, 2, SWIZZLED)),
        f"4x2 {rgba(UNSWIZZLED, '80')}",
    ),
    "X8R8G8B8": (
        xbe(title_image(X8R8G8B8, 4, 2, SWIZZLED)),
        f"4x2 {rgba(UNSWIZZLED, 'ff')}",
    ),
    "no file": (b"", "none"),
    "no xbe": (b"text" * 200, "none"),
    "no section": (xbe(None), "none"),
    "a section of another name": (xbe(WHOLE, b"$$XSIMAGE"), "none"),
    "no XPR0": (xbe(b"XPR1" + WHOLE[4:]), "none"),
    "another format": (xbe(title_image(0x05, 8, 4, DXT1_BLOCKS)), "none"),
    "pixels cut short": (xbe(WHOLE[:-1]), "none"),
    "a file cut short": (xbe(WHOLE)[:-1], "none"),
}


def compact(text: str) -> str:
    size, _, pixels = text.partition(" ")
    return f"{size} {pixels.replace(' ', '')}".strip()


def main() -> int:
    failed = 0
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        host = root / ("host.exe" if os.name == "nt" else "host")
        sources = [HERE / "host.cpp", RUNTIME / "app" / "title_image.cpp"]
        flags = ["-std=c++20", "-Wall", "-Wextra", "-I", RUNTIME]
        subprocess.run(["clang++", *flags, *sources, "-o", host], check=True)
        files = [root / f"{number}.xbe" for number in range(len(CASES))]
        for path, (content, _) in zip(files, CASES.values(), strict=True):
            path.write_bytes(content)
        got = subprocess.check_output([host, *files], text=True).splitlines()
    for (name, (_, expected)), line in zip(CASES.items(), got, strict=True):
        good = line == compact(expected)
        failed += not good
        print(f"PASS {name}" if good else f"FAIL {name}: {line}, expected {compact(expected)}")
    print(f"{'FAIL' if failed else 'PASS'}: {len(CASES)} cases, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
