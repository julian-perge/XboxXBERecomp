#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Writes a stand-in for a game's XBE, so that the game builds without the game.

  uv run sdk/tools/stand_in_xbe.py [GAME FOLDER]

It reads config/*.toml and the sub_<address> names in src of the game folder, and writes
assets/<xbe>. Each address that they name holds a function of a few bytes, and the entry point holds
one of each instruction in SAMPLE, so that the translated code calls the runtime as a game does. The
file has no byte of the game. xbe_recomp translates it as it translates the game, and the executable
that comes out plays no other XBE.

It never replaces a file that it did not write.
"""

import argparse
import re
import struct
import sys
import tomllib
from pathlib import Path

MARK = b"STAND-IN XBE, NOT THE GAME"
BASE = 0x10000
HEADER = 0x1000
RETAIL_ENTRY_KEY = 0xA8FC57AB
RETAIL_THUNK_KEY = 0x5B6D40B6
RET = b"\xc3"
JMP_EAX = b"\xff\xe0"
NOP = b"\x90"
PADDING = 0xCC
THUNK = BASE + 0x800
SAMPLE = """
d9f8 d9f5 d9fe d9ff d9f2 d9f3 d9f0 d9f1 d9fd d9fa d9f4 d9fc d9e1 db28 db38 db18 df38 df18 dfe0 d938
d928 d8d9 f3a5 f3ab f2ae f3a6 fc f00fc101 f00fb111 f00101 8701 f00901 f02101 f03101 f00fc709 0f31
0fa2 fa 0f51c1 f30f51c1 0f53c1 0f52c1 0f58c1 f30f2cc1 f30f2ac1 0fc6c11b 0f28c1 0fc2c101 0f2fc1
0f50c1 0f5dc1 0f5fc1 0fae18 0fae10 0ffdc1 0fe5c1 0f67c1 0fd1c1 0f6fc1 0f77 0f70c11b 0ff5c1 f7e1
f7f1 f7f9 0fafc1 0fa4c805 0facc805 0fa3c8 0fabc8 0fbcc1 0fbdc1 0fc8 99 9e 9f 11c8 19c8 d1d0 d1d8
c1c003 0f94c0 0f44c1 0fb6c1 0fbec1 60 61 9c 9d ffd0 648925 00000000
"""


def read_config(path: Path, xdk: Path) -> dict:
    own = tomllib.loads(path.read_text(encoding="utf-8"))
    parts = []
    if build := own.get("xbe", {}).get("xdk"):
        parts.append(read_config(xdk / str(build) / "layout.toml", xdk))
    parts += [read_config(path.parent / name, xdk) for name in own.get("includes", [])]
    merged: dict = {}
    for part in [*parts, own]:
        for key, value in part.items():
            if isinstance(value, dict):
                merged.setdefault(key, {}).update(value)
            elif isinstance(value, list):
                merged[key] = merged.get(key, []) + value
            else:
                merged[key] = value
    return merged


def code_of(config: dict, sources: list[str]) -> dict[int, bytes]:
    code = {int(address, 0): RET for address in config.get("functions", {})}
    for table in ("symbols", "names"):
        code |= {address: RET for address in config.get(table, {}).values() if address}
    for source in sources:
        code |= {
            int(name, 16): RET
            for name in re.findall(r"(?:\b|__imp__)sub_([0-9A-Fa-f]{8})\b", source)
        }
    code |= {entry["at"]: RET for entry in config.get("function", [])}
    for hook in config.get("hook", []):
        code[hook["at"]] = NOP + RET
        for key in ("on_true", "on_false"):
            if isinstance(hook.get(key), int):
                code.setdefault(hook[key], RET)
    for switch in config.get("switch", []):
        code[switch["at"]] = JMP_EAX
        code |= {target: RET for target in switch["targets"] if target not in code}
    return code


def sample_code(at: int) -> bytes:
    body = bytes.fromhex(SAMPLE) + b"\xff\x15" + struct.pack("<I", THUNK)
    table = at + len(body) + 7
    after = table + 8
    return b"".join((body, b"\xff\x24\x85", struct.pack("<3I", table, after, after + 1), NOP, RET))


def build_xbe(config: dict, sources: list[str], build: int) -> bytes:
    xbe = config["xbe"]
    code = code_of(config, sources)
    entry = xbe.get("entry") or min(code, default=BASE + HEADER)
    code.setdefault(entry, RET)
    start = min(code)
    if start < BASE + HEADER:
        sys.exit(f"{start:#x} is below the first section of an XBE.")
    sample = max(code) + 32 & ~15
    code[entry] = b"\xe9" + struct.pack("<i", sample - entry - 5)
    code[sample] = sample_code(sample)
    text = bytearray([PADDING]) * (sample + len(code[sample]) - start)
    for address, body in sorted(code.items()):
        text[address - start : address - start + len(body)] = body

    header = bytearray(HEADER)
    header[:4] = b"XBEH"
    certificate, sections, name = (BASE + at for at in (0x200, 0x400, 0x600))
    struct.pack_into("<3I", header, 0x104, BASE, HEADER, start + len(text) - BASE)
    struct.pack_into("<I", header, 0x110, 0x178)
    struct.pack_into("<3I", header, 0x118, certificate, 1, sections)
    struct.pack_into("<I", header, 0x128, entry ^ RETAIL_ENTRY_KEY)
    struct.pack_into("<I", header, 0x158, THUNK ^ RETAIL_THUNK_KEY)
    struct.pack_into("<2I", header, 0x160, 1, BASE + 0x700)
    struct.pack_into("<I", header, 0x200, 0x1D0)
    struct.pack_into("<I", header, 0x208, xbe.get("title", 0))
    struct.pack_into("<6I", header, 0x400, 6, start, len(text), HEADER, len(text), name)
    section = (xbe.get("code_sections") or [".text"])[0].encode()
    header[0x600 : 0x600 + len(section)] = section
    struct.pack_into("<8s4H", header, 0x700, b"XAPILIB", 1, 0, build, 0)
    struct.pack_into("<I", header, THUNK - BASE, 0x80000001)
    header[0xF00 : 0xF00 + len(MARK)] = MARK
    return bytes(header + text)


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("game", nargs="?", type=Path, default=Path())
    game = parser.parse_args().game
    xdk = Path(__file__).resolve().parent.parent / "xdk"
    newest = max(int(path.parent.name) for path in xdk.glob("*/signatures.toml"))
    sources = [
        path.read_text(encoding="utf-8")
        for path in sorted((game / "src").rglob("*"))
        if path.suffix in {".cpp", ".h"}
    ]
    configs = [
        config
        for path in sorted((game / "config").glob("*.toml"))
        if "path" in (config := read_config(path, xdk)).get("xbe", {})
    ]
    if not configs:
        sys.exit(f"No file in {game / 'config'} has [xbe] path.")
    for config in configs:
        path = game / config["xbe"]["path"]
        if path.exists() and MARK not in path.read_bytes()[:HEADER]:
            sys.exit(f"{path} is not a stand-in, so it stays as it is.")
        path.parent.mkdir(parents=True, exist_ok=True)
        data = build_xbe(config, sources, config["xbe"].get("xdk", newest))
        if not path.exists() or path.read_bytes() != data:
            path.write_bytes(data)
        print(f"{path}: a stand-in, {path.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
