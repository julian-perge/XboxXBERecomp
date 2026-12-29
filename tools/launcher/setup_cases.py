#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Runs the setup step of a built game the way a launcher does, also when it goes wrong.

  uv run tools/launcher/setup_cases.py GAME --disc DISC [--other DISC] [--work DIR]
                                       [--small-drive DIR] [CASE ...]

GAME is the program or .app in an unpacked test copy. On macOS this removes the quarantine mark
from that app before each start. DISC is the disc image, and --other the image of another Xbox game.
Each case gets a data folder below --work (default: a new temporary folder). Without a CASE every
case runs:

  first            an empty data folder: exit code 0
  second           the same folder again: 0, and "Already built" is the only line
  kill-translate   killed in that step, then run again: 0
  kill-compile     the same while it compiles
  kill-link        the same while it links
  kill-update      interrupt a relink with and without --data, then check that both rebuild.
                   For an app the second run sets RECOMPLAUNCHER_DATA to keep the test private.
  two-at-once      two setups of one folder at the same time: 0 and 0
  wrong-disc       the image of --other: 2
  empty-file       a file of 0 bytes as the image: 2
  cut-image        the first 3 GB of the image: 2
  only-xbe         a folder with only default.xbe and a file that Finder makes: 2
  read-only        a data folder, or one folder in it, that cannot be written: 6. Not on Windows
  full-drive       a small drive that fills up while it compiles: 5, then 0 once there is room. It
                   needs an empty drive with 1.1 to 2 GB. On macOS the script makes one, on another
                   system --small-drive names its folder

A case fails with another exit code, with a line on stdout that is neither progress nor the reason,
with anything on stderr, or when a process of the setup is left 2 seconds later. The exit code of
the script is 1 when a case failed or could not run.
"""

import argparse
import contextlib
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from collections.abc import Callable, Iterator
from dataclasses import dataclass, field
from pathlib import Path

from release_file import app_executable

WINDOWS = os.name == "nt"
PROGRESS = re.compile(r"progress [01]\.\d{3} \S.*")
# the shell that game_code_sdl.cpp starts beside the compilers, to end them with the game
WATCHER = "read line; kill -KILL 0"
LEFT_AFTER_S = 2
LIMIT_S = 600


def processes(data: Path) -> dict[int, str]:
    """The command lines that name the data folder, and the watchers, by process."""
    if WINDOWS:
        query = 'Get-CimInstance Win32_Process | % { "$($_.ProcessId) $($_.CommandLine)" }'
        command = ["powershell", "-NoProfile", "-Command", query]
    else:
        command = ["ps", "-axww", "-o", "pid=,command="]
    listed = subprocess.run(command, capture_output=True, text=True, errors="replace", check=True)
    found = {}
    for line in listed.stdout.splitlines():
        pid, _, text = line.strip().partition(" ")
        if pid.isdigit() and (str(data) in text or WATCHER in text):
            found[int(pid)] = text
    return found


class Setup:
    """One run of the setup step."""

    def __init__(
        self,
        game: Path,
        disc: Path,
        data: Path | None,
        at: str = "",
        then: Callable[[Setup], None] | None = None,
        *,
        via_env: bool = False,
    ) -> None:
        """Starts it. The first line that matches `at` calls `then`."""
        env = {k: v for k, v in os.environ.items() if k != "RECOMPLAUNCHER_DATA"}
        if game.suffix == ".app":
            contents = game / "Contents"
            name = app_executable((contents / "Info.plist").read_bytes())
            if sys.platform == "darwin":
                subprocess.run(["/usr/bin/xattr", "-dr", "com.apple.quarantine", game], check=True)
            game = contents / "MacOS" / name
        self.lines: list[str] = []
        self.stderr = b""
        self.began = time.monotonic()
        self.program = game
        self.build = data / "build" if data else game.parent
        command = [game, "--prepare", "--game", disc]
        if via_env:
            env["RECOMPLAUNCHER_DATA"] = str(data)
        elif data:
            command.extend(["--data", data])
        self.process = subprocess.Popen(
            command,
            cwd=game.parent,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            process_group=None if WINDOWS else 0,
        )
        self.reader = threading.Thread(target=self.read, args=(at, then))
        self.errors = threading.Thread(target=self.read_errors)
        self.reader.start()
        self.errors.start()

    def read(self, at: str, then: Callable[[Setup], None] | None) -> None:
        for raw in self.process.stdout:
            line = raw.decode(errors="replace").rstrip("\r\n")
            self.lines.append(line)
            if then and re.search(at, line):
                then(self)
                then = None

    def read_errors(self) -> None:
        self.stderr = self.process.stderr.read()

    def kill(self) -> None:
        if WINDOWS:
            self.process.kill()
        else:
            os.killpg(self.process.pid, signal.SIGKILL)

    def wait(self) -> int:
        try:
            self.process.wait(LIMIT_S)
        except subprocess.TimeoutExpired:
            self.kill()
            self.process.wait()
        self.seconds = time.monotonic() - self.began
        self.reader.join()
        self.errors.join()
        return self.process.returncode

    @property
    def last(self) -> str:
        return self.lines[-1] if self.lines else ""


@dataclass
class Bench:
    game: Path
    disc: Path
    other: Path | None
    work: Path
    small_drive: Path | None
    faults: list[str] = field(default_factory=list)
    set_up: Path | None = None

    def check(self, ok: bool, fault: str) -> None:
        if not ok:
            self.faults.append(fault)

    def report(self, name: str, setup: Setup, code: int) -> None:
        """Prints one run, and checks its exit code and what it printed."""
        got = setup.wait()
        print(f"     {name}: exit {got}, {setup.seconds:.2f} s, {setup.last}", flush=True)
        self.check(got == code, f"{name}: exit code {got}, not {code}")
        rest = [line for line in setup.lines[:-1] if not PROGRESS.fullmatch(line)]
        self.check(not rest, f"{name}: other lines on stdout: {rest}")
        self.check(not setup.stderr, f"{name}: stderr has {setup.stderr[:300]!r}")
        wrong = "start the game" in "".join(setup.lines)
        self.check(not wrong, f"{name}: it tells the player to start the game")
        if code == 0:
            self.check(setup.last.startswith("progress 1.000 "), f"{name}: it did not finish")
            stamps = list(setup.build.glob("*_built.txt"))
            self.check(bool(stamps), f"{name}: no stamp in {setup.build}")
        if code == 2:
            refused = setup.last.startswith("wrong-input game ")
            self.check(refused and len(setup.lines) == 1, f"{name}: it printed {setup.lines}")

    def run(self, name: str, disc: Path, data: Path, code: int) -> Setup:
        setup = Setup(self.game, disc, data)
        self.report(name, setup, code)
        return setup

    def data(self, name: str) -> Path:
        folder = self.work / name
        folder.mkdir()
        return folder

    def first(self) -> Path:
        """The data folder of a finished setup."""
        if not self.set_up:
            self.set_up = self.data("first")
            self.run("first setup", self.disc, self.set_up, 0)
        return self.set_up

    def second(self) -> None:
        setup = self.run("second setup", self.disc, self.first(), 0)
        already = ["progress 1.000 Already built"]
        self.check(setup.lines == already, f"second setup: it printed {setup.lines}")

    def killed(self, name: str, at: str, stage: str, wait_s: float = 0) -> None:
        """Kills a setup at a line of its progress, then runs it again."""

        def kill(setup: Setup) -> None:
            time.sleep(wait_s)
            setup.kill()

        data = self.data(name)
        setup = Setup(self.game, self.disc, data, at, kill)
        code = setup.wait()
        print(f"     killed: exit {code}, {setup.seconds:.2f} s, {setup.last}", flush=True)
        self.check(code not in (0, None), "killed: it had finished before the kill")
        self.check(stage in setup.last, f"killed: not in the step {stage!r}: {setup.last}")
        left = self.left_behind(data)
        self.check(not left, f"killed: still running: {left}")
        self.run("run after the kill", self.disc, data, 0)

    def kill_update(self) -> None:
        first = shutil.copytree(self.first(), self.work / "update-data")
        install = self.data("kill-update")
        if self.game.suffix == ".app":
            # Change the recorded compiler key instead of editing the signed app.
            game = self.game
            for stamp in (first / "build").glob("*_built.txt"):
                stamp.write_bytes(stamp.read_bytes().rstrip() + b" old")
            shutil.copytree(first, install, dirs_exist_ok=True)
            second = install
        else:
            game = install / self.game.name
            for path in self.game.parent.iterdir():
                if path == self.game or path.suffix in {".dll", ".so", ".dylib"}:
                    shutil.copy2(path, install)
            compiler = install / "compiler"
            shutil.copytree(
                self.game.parent / "compiler", compiler, ignore=shutil.ignore_patterns("work")
            )
            shutil.copytree(first / "build", install, dirs_exist_ok=True)
            shutil.copytree(first / "cache" / "work", compiler / "work")
            with (compiler / "config" / "game.toml").open("ab") as config:
                config.write(b"\n# update\n")
            second = None
        suffix = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")
        for label, data in (("with --data", first), ("without --data", second)):
            via_env = data == install
            setup = Setup(game, self.disc, data, "Linking", Setup.kill, via_env=via_env)
            code = setup.wait()
            print(f"     {label}: exit {code}, {setup.last}", flush=True)
            self.check(code != 0 and "Linking" in setup.last, f"{label}: did not kill the link")
            self.check(not self.left_behind(self.work), f"{label}: process left after kill")
            self.check(not list(setup.build.glob("*_built.txt")), f"{label}: stamp survived")
            library = setup.build / (setup.program.stem + suffix)
            self.check(not library.exists(), f"{label}: library survived")
            retry = Setup(game, self.disc, data, via_env=via_env)
            self.report(f"retry {label}", retry, 0)
            self.check(retry.last == "progress 1.000 Ready to play", f"{label}: no rebuild")

    def left_behind(self, data: Path) -> dict[int, str]:
        for _ in range(LEFT_AFTER_S * 10):
            left = {k: v for k, v in processes(data).items() if k not in self.before}
            if not left:
                break
            time.sleep(0.1)
        return left

    def two_at_once(self) -> None:
        data = self.data("two-at-once")
        setups = [Setup(self.game, self.disc, data) for _ in range(2)]
        for number, setup in enumerate(setups, 1):
            self.report(f"setup {number} of 2", setup, 0)

    def wrong(self, name: str, disc: Path) -> None:
        self.run(name, disc, self.data(name), 2)

    def wrong_disc(self) -> None:
        if self.other:
            self.wrong("wrong-disc", self.other)
        else:
            self.faults.append("it needs --other")

    def empty_file(self) -> None:
        image = self.work / "empty.iso"
        image.touch()
        self.wrong("empty-file", image)

    def cut_image(self) -> None:
        image = self.work / "cut.iso"
        with self.disc.open("rb") as whole, image.open("wb") as cut:
            for _ in range(192):
                cut.write(whole.read(16 << 20))
        self.wrong("cut-image", image)
        image.unlink()

    def only_xbe(self) -> None:
        folder = self.data("disc-only-xbe")
        for xbe in (self.first() / "cache" / "work").glob("*/default.xbe"):
            shutil.copy(xbe, folder)
        (folder / ".DS_Store").touch()
        self.wrong("only-xbe", folder)

    def read_only(self) -> None:
        for name in (".", "build", "cache/work", "logs"):
            data = self.work / f"read-only-{Path(name).name}"
            folder = data / name
            folder.mkdir(parents=True)
            folder.chmod(0o500)
            setup = self.run(f"read-only {name}", self.disc, data, 6)
            self.check(setup.last.endswith(f": {folder}"), f"it does not name {folder}")
            folder.chmod(0o700)

    def full_drive(self) -> None:
        if not self.small_drive and sys.platform != "darwin":
            self.faults.append("it needs --small-drive")
            return
        with small_drive(self.work, self.small_drive) as drive:
            filler = drive / "filler"
            data = drive / "data"
            setup = Setup(self.game, self.disc, data, "Compiling", lambda _: fill(filler))
            self.report("full drive", setup, 5)
            self.check(filler.exists(), "full drive: the setup ended before the drive was filled")
            filler.unlink(missing_ok=True)
            self.run("run with room again", self.disc, data, 0)
            shutil.rmtree(data)

    def case(self, name: str, run: Callable[[Bench], object]) -> bool:
        self.faults = []
        self.before = processes(self.work)
        run(self)
        left = self.left_behind(self.work)
        self.check(not left, f"still running: {left}")
        print(
            f"{'FAIL' if self.faults else 'PASS'} {name}", *self.faults, sep="\n     ", flush=True
        )
        return not self.faults


@contextlib.contextmanager
def small_drive(work: Path, given: Path | None) -> Iterator[Path]:
    if given:
        yield given
        return
    image, folder = work / "small.sparseimage", work / "small"
    make = ["-size", "1300m", "-fs", "HFS+", "-type", "SPARSE", "-volname", "setup-cases", "-quiet"]
    subprocess.run(["hdiutil", "create", *make, image], check=True)
    attach = ["-nobrowse", "-quiet", "-mountpoint", folder]
    subprocess.run(["hdiutil", "attach", image, *attach], check=True)
    try:
        yield folder
    finally:
        subprocess.run(["hdiutil", "detach", folder, "-force", "-quiet"], check=True)


def fill(file: Path) -> None:
    """Writes until the drive has no byte left."""
    with file.open("wb", buffering=0) as out:
        for size in (16 << 20, 4096, 1):
            with contextlib.suppress(OSError):
                while True:
                    out.write(bytes(size))


CASES: dict[str, Callable[[Bench], object]] = {
    "first": Bench.first,
    "second": Bench.second,
    "kill-translate": lambda b: b.killed("kill-translate", "Translating", "Translating", 0.2),
    "kill-compile": lambda b: b.killed("kill-compile", r", file [2-4]\d of ", "Compiling"),
    "kill-link": lambda b: b.killed("kill-link", "Linking", "Linking"),
    "kill-update": Bench.kill_update,
    "two-at-once": Bench.two_at_once,
    "wrong-disc": Bench.wrong_disc,
    "empty-file": Bench.empty_file,
    "cut-image": Bench.cut_image,
    "only-xbe": Bench.only_xbe,
    "read-only": Bench.read_only,
    "full-drive": Bench.full_drive,
}


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    cases = [name for name in CASES if not WINDOWS or name != "read-only"]
    parser.add_argument("game", type=Path)
    parser.add_argument("case", nargs="*", choices=[*cases, []], metavar="CASE")
    parser.add_argument("--disc", type=Path, required=True)
    parser.add_argument("--other", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--small-drive", type=Path)
    args = parser.parse_args()
    if args.work:
        args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="setup-cases-", dir=args.work)).resolve()
    game, disc = args.game.resolve(), args.disc.resolve()
    bench = Bench(game, disc, args.other and args.other.resolve(), work, args.small_drive)
    names = args.case or cases
    try:
        failed = [name for name in names if not bench.case(name, CASES[name])]
    finally:
        shutil.rmtree(work)
    print(
        f"{'FAIL' if failed else 'PASS'}: {len(names) - len(failed)} of {len(names)} cases passed"
    )
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
