#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parents[1] / "runtime"


def main() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        host = root / ("key.exe" if os.name == "nt" else "key")
        sources = [HERE / "key.cpp", RUNTIME / "kernel" / "crypto.cpp"]
        subprocess.run(["clang++", "-std=c++20", "-I", RUNTIME, *sources, "-o", host], check=True)

        def key(folder: Path) -> str:
            result = subprocess.check_output([host, folder], text=True).strip()
            assert re.fullmatch("[0-9a-f]{40}", result), result
            return result

        compiler = root / "compiler"
        tool = compiler / ("xbe_recomp.exe" if os.name == "nt" else "xbe_recomp")
        config = compiler / "config" / "game.toml"
        symbol = compiler / "xdk" / "nested" / "symbols"
        for path in (tool, config, symbol):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x00ab")
        original = key(compiler)
        (config.parent / ".DS_Store").touch()
        assert key(compiler) == original, "Finder metadata"
        for path in (tool, config, symbol):
            path.write_bytes(b"\x00ac")
            assert key(compiler) != original, path
            path.write_bytes(b"\x00ab")
            os.utime(path, (1000000000, 1000000000))
        assert key(compiler) == original, "file times"
        copy = shutil.copytree(compiler, root / "other" / "compiler")
        assert key(copy) == original, "parent folder"
        symbol.rename(symbol.with_name("renamed"))
        assert key(compiler) != original, "relative name"
        print("Recompiler, config, nested XDK file, times, parent folder and rename passed.")


if __name__ == "__main__":
    main()
