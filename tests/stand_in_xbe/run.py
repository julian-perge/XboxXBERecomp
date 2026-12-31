#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Checks that xbe_recomp translates the stand-in XBE of `recomp xbe stand-in`.

  uv run tests/stand_in_xbe/run.py

The game here is made up and uses each part of a config that names an address.
"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "stand_in_xbe"
# tests/x86_oracle builds the same program in this folder, so the second of the two tests has it
TOOLS = REPO / "out" / "x86_oracle" / "host-tools"
MAKE = ("blood", "run", "recomp.main", "--", "xbe", "stand-in")

CONFIG = """
includes = ["more.toml"]
[xbe]
path = "assets/default.xbe"
title = 0x12345678
entry = 0x20000
xdk = 5558
out = "generated/game"
partitions = 2
code_sections = [".text", "D3D"]
library = "Game.dll"
[functions]
"0x21000" = ""
[symbols]
D3DDevice_Swap = 0x22000
D3DDevice_Clear = 0
[[hook]]
at = 0x23000
call = "Hook"
on_true = "ret"
[[function]]
at = 0x23000
[[function]]
at = 0x24000
end = 0x24010
[[switch]]
at = 0x24000
targets = [0x24004, 0x24008]
"""
SOURCE = """
X86_FUNC(__imp__sub_00026000);
X86_FUNC(sub_00027000) { __imp__sub_00026000(ctx, base); }
"""
FUNCTIONS = {0x20000, 0x21000, 0x22000, 0x23000, 0x24000, 0x25000, 0x26000, 0x27000}


def run(*command: str | Path) -> subprocess.CompletedProcess:
    return subprocess.run(command, cwd=REPO, capture_output=True, text=True, check=False)


def build_recompiler() -> Path:
    configure = ["cmake", "-S", REPO / "cmake" / "host-tools", "-B", TOOLS, "-G", "Ninja"]
    configure += ["-DCMAKE_BUILD_TYPE=Release"]
    configure += ["-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]
    if not (TOOLS / "CMakeCache.txt").exists():
        subprocess.run(configure, check=True)
    subprocess.run(["cmake", "--build", TOOLS, "--target", "xbe_recomp"], check=True)
    return TOOLS / ("xbe_recomp.exe" if os.name == "nt" else "xbe_recomp")


def main() -> int:
    shutil.rmtree(OUT, ignore_errors=True)
    files = {"config/game.toml": CONFIG, "src/game/hooks.cpp": SOURCE}
    files["config/more.toml"] = '[functions]\n"0x25000" = ""\n'
    for name, text in files.items():
        (OUT / name).parent.mkdir(parents=True, exist_ok=True)
        (OUT / name).write_text(text, encoding="utf-8")
    failed = []
    xbe = OUT / "assets" / "default.xbe"

    made = run(*MAKE, OUT)
    if made.returncode:
        sys.exit(f"FAIL: {' '.join(MAKE)} ended with {made.returncode}: {made.stderr}")
    config = OUT / "config" / "game.toml"
    recompiled = run(build_recompiler(), config, "--xdk", REPO / "xdk")
    if recompiled.returncode:
        sys.exit(f"FAIL: xbe_recomp refuses the stand-in: {recompiled.stderr}")
    exports = (OUT / "generated" / "game" / "exports.def").read_text(encoding="utf-8").split()
    failed += [
        f"no function at {address:#x}"
        for address in sorted(FUNCTIONS)
        if f"__imp__sub_{address:08X}" not in exports
    ]
    code = "".join(p.read_text(encoding="utf-8") for p in (OUT / "generated/game").glob("*.cpp"))
    failed += [
        f"no {name} in the code" for name in ("Hook(ctx", "fmod(", "try {") if name not in code
    ]
    if "unimplemented" in code:
        failed.append("xbe_recomp does not know an instruction of the sample")

    before = xbe.stat().st_mtime_ns
    run(*MAKE, OUT)
    if xbe.stat().st_mtime_ns != before:
        failed.append("a second run writes the same file again, which rebuilds the game")
    game = b"XBEH" + bytes(0x2000)
    xbe.write_bytes(game)
    if run(*MAKE, OUT).returncode != 1 or xbe.read_bytes() != game:
        failed.append("it replaces an XBE that is not a stand-in")
    print("\n".join([*(f"FAIL {why}" for why in failed), "FAIL" if failed else "PASS"]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
