#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Checks what a launcher sees of the setup step: --prepare, --game and --data.

  uv run tests/setup/run.py

It compiles prepare.cpp and the disc check of the runtime with a stand-in for the build of the game
code (host.cpp), so it needs no game. The discs are made here.
"""

import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
from collections.abc import Callable
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "setup"
HOST = OUT / ("host.exe" if os.name == "nt" else "host")
STAND_IN_HOST = HOST.with_stem("stand_in_host")
SECTOR = 2048
PROGRESS = re.compile(r"progress [01]\.\d{3} \S.*")


def xbe(title: str) -> bytes:
    base, entry_key, thunk_key = 0x10000, 0xA8FC57AB, 0x5B6D40B6
    image = bytearray(0x1000)
    image[:4] = b"XBEH"
    fields = {0x104: base, 0x108: 0x1000, 0x10C: 0x1000, 0x118: base + 0x200}
    fields |= {0x128: base ^ entry_key, 0x158: base ^ thunk_key}
    for at, value in fields.items():
        struct.pack_into("<I", image, at, value)
    name = title.encode("utf-16-le")
    image[0x20C : 0x20C + len(name)] = name
    return bytes(image)


def disc_image(files: dict[str, bytes]) -> bytes:
    """An Xbox disc image with these files in its root, in this order."""
    magic = b"MICROSOFT*XBOX*MEDIA"
    table, data = bytearray(), bytearray()
    for name, content in files.items():
        last = name == list(files)[-1]
        size = 14 + len(name) + (-(14 + len(name)) % 4)
        right = 0 if last else (len(table) + size) // 4
        sector = 34 + len(data) // SECTOR
        entry = struct.pack("<HHIIBB", 0, right, sector, len(content), 0x80, len(name))
        table += (entry + name.encode()).ljust(size, b"\xff")
        data += content + bytes(-len(content) % SECTOR)
    volume = bytearray(SECTOR)
    volume[: len(magic)] = magic
    struct.pack_into("<II", volume, 0x14, 33, len(table))
    volume[0x7EC : 0x7EC + len(magic)] = magic
    return bytes(32 * SECTOR) + volume + table.ljust(SECTOR, b"\xff") + data


GAME = xbe("Test Game")
RELEASE = xbe("Test Game, another release")


def build() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "image_symbols.h").write_text('#define IMAGE_XBE "default.xbe"\n')
    runtime = REPO / "runtime"
    sources = [
        HERE / "host.cpp",
        runtime / "app" / "prepare.cpp",
        runtime / "app" / "game_files.cpp",
    ]
    sources += [runtime / "kernel" / "disc.cpp", runtime / "kernel" / "crypto.cpp"]
    sources += [runtime / "core" / "log.cpp", runtime / "core" / "host.cpp"]
    flags = ["-std=c++20", "-O1", "-g", "-DNDEBUG", "-Wall", "-Wextra", "-I", runtime, "-I", OUT]
    flags += [f'-DGAME_SHA1="{hashlib.sha1(GAME).hexdigest()}"']
    flags += [f'-DRELEASE_SHA1="{hashlib.sha1(RELEASE).hexdigest()}"']
    subprocess.run(["clang++", *flags, *sources, "-o", HOST], check=True)
    subprocess.run(["clang++", *flags, "-DXBE_STAND_IN", *sources, "-o", STAND_IN_HOST], check=True)


class Setup:
    """A folder with the discs, in which the setup step runs."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.data = root / "data"
        self.host = HOST
        self.failed: list[str] = []
        self.checks = 0
        files = {"default.xbe": GAME, "sound.bin": b"s" * 5000}
        whole = disc_image(files)
        other = disc_image({"default.xbe": xbe("Another Game"), "sound.bin": b"s"})
        untitled = disc_image({"default.xbe": b"no title", "sound.bin": b"s"})
        discs = {"game.iso": whole, "cut.iso": whole[:-SECTOR], "empty.iso": b""}
        discs |= {"release.iso": disc_image({"default.xbe": RELEASE, "sound.bin": b"s"})}
        discs |= {"other.iso": other, "untitled.iso": untitled}
        discs |= {"no_xbe.iso": disc_image({"sound.bin": b"s"})}
        for name, content in discs.items():
            (root / name).write_bytes(content)
        for folder, names in {"files": files, "only_xbe": ["default.xbe"], "nothing": []}.items():
            (root / folder).mkdir()
            for name in names:
                (root / folder / name).write_bytes(files[name])

    def check(self, ok: bool, what: str) -> None:
        self.checks += 1
        if not ok:
            self.failed.append(what)

    def outside(self) -> set[Path]:
        return {path for path in self.root.rglob("*") if self.data not in [path, *path.parents]}

    def run(
        self, name: str, code: int, last: str, *args: str | Path, log: int = 0, **env: str
    ) -> list[str]:
        """Runs the step and checks its exit code, its last line and what it wrote."""
        before = self.outside()
        done = subprocess.run(
            [self.host, "--prepare", *args],
            capture_output=True,
            check=False,
            cwd=self.root,
            env={k: v for k, v in os.environ.items() if k != "RECOMPLAUNCHER_DATA"} | env,
            timeout=30,
        )
        lines = done.stdout.decode().splitlines()
        self.check(done.returncode == code, f"{name}: exit code {done.returncode}, not {code}")
        self.check(lines[-1:] == [last], f"{name}: the last line is {lines[-1:]}, not {last!r}")
        rest = [line for line in lines[:-1] if not PROGRESS.fullmatch(line)]
        self.check(len(rest) == log, f"{name}: {len(rest)} lines of a log, not {log}: {rest}")
        self.check(not done.stderr, f"{name}: stderr has {done.stderr!r}")
        new = self.outside() - before
        self.check(not new, f"{name}: new files outside the data folder: {sorted(new)}")
        return lines


def ends(s: Setup) -> None:
    disc = ["--game", s.root / "game.iso", "--data", s.data]
    lines = s.run("first setup", 0, "progress 1.000 Ready to play", *disc)
    s.check("progress 0.490 Compiling. A while" in lines, f"first setup: no progress in {lines}")
    lines = s.run("second setup", 0, "progress 1.000 Already built", *disc)
    s.check(len(lines) == 1, f"second setup: more than one line: {lines}")
    (s.data / "build" / "game_code").write_text("broken")
    s.run("damaged library", 0, "progress 1.000 Ready to play", *disc)
    s.check((s.data / "logs" / "test-setup.log").exists(), "the log is not in the data folder")

    full = "The drive of the game is full. Free 1 GB, then set the game up again."
    for name, code, last, log in [
        ("no_compiler", 3, "No compiler.", 0),
        ("release", 4, "Run this: xattr", 0),
        ("no_space", 5, "It needs 1 GB.", 0),
        ("full", 5, full, 0),
        ("folder", 6, "No folder.", 0),
        ("failed", 7, "Compiling a.cpp failed.", 5),
    ]:
        (s.data / "build" / "game_code").unlink(missing_ok=True)
        s.run(name, code, last, *disc, log=log, SETUP_BUILD=name)
    log = s.data / "logs" / "test-setup.log"
    last = f"The game's code was built but does not load. The log is {log}"
    s.run("does not load", 8, last, *disc, SETUP_BUILD="damaged")

    for number, folder in enumerate((".", "build", "cache/work", "logs")):
        s.data = s.root / f"blocked{number}"
        blocked = s.data / folder
        blocked.parent.mkdir(parents=True, exist_ok=True)
        blocked.write_text("a file where the folder should be")
        last = f"The game cannot write to its folder: {blocked}"
        s.run(f"blocked {folder}", 6, last, "--game", s.root / "game.iso", "--data", s.data)


def wrong_discs(s: Setup) -> None:
    for name in (".DS_Store", "desktop.ini", "Thumbs.db"):
        (s.root / "only_xbe" / name).write_text("made by the file manager")
    choose = "Choose the Xbox disc of Test Game."
    image = "This file is no Xbox disc image. Choose the disc image (.iso) of Test Game."
    release = "not the release that this game was made from."
    release += " Choose the disc of Test Game for the original Xbox."
    only = "This folder has only default.xbe. Choose the folder with all files of the disc."
    for name, why in {
        "other.iso": f'This disc is "Another Game", {release}',
        "untitled.iso": f"This is another Xbox disc, {release}",
        "empty.iso": image,
        "cut.iso": "This disc image is cut short. Copy it again, or choose another copy.",
        "no_xbe.iso": f"This disc image has no default.xbe. {choose}",
        "only_xbe": only,
        "nothing": f"This folder has no default.xbe. {choose}",
        "gone.iso": f"The disc is not there any more: {s.root / 'gone.iso'}",
    }.items():
        args = ["--game", s.root / name, "--data", s.data]
        lines = s.run(name, 2, f"wrong-input game {why}", *args)
        s.check(len(lines) == 1, f"{name}: more than one line: {lines}")
    last = f"wrong-input game No disc was chosen. {choose}"
    s.run("no --game", 2, last, "--data", s.data)
    s.run("empty --game", 2, last, "--game=", "--data", s.data)
    s.check(not (s.data / "build").exists(), "a wrong disc started a build")


def arguments(s: Setup) -> None:
    ready = "progress 1.000 Ready to play"
    game = s.root / "game.iso"
    apart = s.run("apart", 0, ready, "--game", game, "--data", s.data)
    (s.data / "build" / "game_code").unlink(missing_ok=True)
    joined = s.run("joined", 0, ready, f"--game={game}", f"--data={s.data}")
    s.check(apart == joined, f"--game X printed {apart}, --game=X printed {joined}")
    (s.data / "build" / "game_code").unlink(missing_ok=True)
    s.run("folder of files", 0, ready, "--game", s.root / "files", "--data", s.data)
    (s.data / "build" / "game_code").unlink(missing_ok=True)
    other = str(s.root / "variable")
    s.run("--data wins", 0, ready, "--game", game, "--data", s.data, RECOMPLAUNCHER_DATA=other)
    s.data = s.root / "variable"
    s.run("variable", 0, ready, "--game", game, RECOMPLAUNCHER_DATA=other)
    s.check(
        (s.data / "build" / "game_code").exists(), "the variable alone does not name the folder"
    )


def releases(s: Setup) -> None:
    release = ["--game", s.root / "release.iso", "--data", s.data]
    s.run("another release", 0, "progress 1.000 Ready to play", *release)
    s.data = s.root / "stand_in"
    s.host = STAND_IN_HOST
    s.run(
        "its own XBE",
        0,
        "progress 1.000 Ready to play",
        "--game",
        s.root / "game.iso",
        *release[2:3],
        s.data,
    )
    why = (
        "This build was made from a stand-in and plays no game. Choose the Xbox disc of Test Game."
    )
    s.data = s.root / "stand_in_release"
    s.run("another release in a stand-in", 2, f"wrong-input game {why}", *release[:3], s.data)


def main() -> int:
    build()
    groups: list[Callable[[Setup], None]] = [ends, wrong_discs, arguments, releases]
    checks, failed = 0, []
    for group in groups:
        with tempfile.TemporaryDirectory(dir=OUT) as folder:
            setup = Setup(Path(folder))
            group(setup)
        checks += setup.checks
        failed += setup.failed
    result = f"{'FAIL' if failed else 'PASS'}: {checks} checks, {len(failed)} failed"
    print("\n".join([*(f"FAIL {why}" for why in failed), result]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
