#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import os
import re
import subprocess
import sys
import tempfile
import threading
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if os.name == "nt":
    import _winapi

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "log"
WINDOWS = os.name == "nt"
HOST = OUT / ("host.exe" if WINDOWS else "host")
WAIT_S = 5
REPEATS = 10
ENDS = ["return", "segv", "abort", *(["heap"] if WINDOWS else [])]

Reader = Callable[[], bytes]


def build() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    flags = ["-std=c++20", "-O1", "-g", "-DNDEBUG", "-Wall", "-Wextra", "-pthread"]
    sources = [HERE / "host.cpp", REPO / "runtime" / "core" / "log.cpp"]
    subprocess.run(["clang++", *flags, "-I", REPO / "runtime", *sources, "-o", HOST], check=True)


def command(folder: str, end: str, lines: int, width: int) -> list[str]:
    return [str(HOST), folder, end, str(lines), str(width)]


def unread_stderr(folder: Path, lines: int, width: int) -> tuple[subprocess.Popen[bytes], Reader]:
    host = subprocess.Popen(
        command(str(folder), "return", lines, width),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return host, host.stderr.read


def unread_file(folder: Path, lines: int, width: int) -> tuple[subprocess.Popen[bytes], Reader]:
    if WINDOWS:
        logs = rf"\\.\pipe\{folder.name}"
        pipe = _winapi.CreateNamedPipe(
            rf"{logs}\test.log", _winapi.PIPE_ACCESS_DUPLEX, 0, 1, 4096, 4096, 0, 0
        )

        def part() -> bytes:
            try:
                return _winapi.ReadFile(pipe, 65536)[0]
            except BrokenPipeError:
                return b""

    else:
        logs = str(folder)
        os.mkfifo(folder / "test.log")
        pipe = os.open(folder / "test.log", os.O_RDONLY | os.O_NONBLOCK)

        def part() -> bytes:
            os.set_blocking(pipe, True)
            return os.read(pipe, 65536)

    host = subprocess.Popen(
        command(logs, "return", lines, width), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL
    )
    return host, lambda: b"".join(iter(part, b""))


def log_while_blocked(open_unread: Callable, lines: int, width: int) -> tuple[bool, bytes]:
    with tempfile.TemporaryDirectory(dir=OUT, ignore_cleanup_errors=True) as folder:
        host, read = open_unread(Path(folder), lines, width)
        written = threading.Event()
        threading.Thread(
            target=lambda: host.stdout.readline() and written.set(), daemon=True
        ).start()
        went_on = written.wait(WAIT_S)
        log = read()
        host.wait(WAIT_S)
        return went_on, log


def line_numbers(log: bytes, width: int) -> list[int]:
    return [int(n) for n in re.findall(rb"\] line (\d+) x{%d}\r?\n" % width, log)]


def blocked_output(name: str, open_unread: Callable) -> str | None:
    went_on, log = log_while_blocked(open_unread, 4000, 180)
    if not went_on:
        return f"{name} blocked: the logging thread still waited after {WAIT_S} s"
    if line_numbers(log, 180) != list(range(1, 4001)):
        return f"{name} blocked: the 4000 lines did not arrive complete and in order"
    print(f"ok   {name} blocked: the thread went on, then 4000 of 4000 lines arrived in order")
    return None


def last_line(end: str) -> str | None:
    kept = {"file": 0, "stderr": 0}
    for _ in range(REPEATS):
        with tempfile.TemporaryDirectory(dir=OUT) as folder:
            host = subprocess.run(command(folder, end, 200, 180), capture_output=True, check=False)
            logs = {"file": (Path(folder) / "test.log").read_bytes(), "stderr": host.stderr}
        if (host.returncode == 0) != (end == "return"):
            return f"{end}: the host ended with {host.returncode}"
        for output, log in logs.items():
            handled = end not in ("segv", "abort") or b"error: signal" in log.splitlines()[-1]
            kept[output] += handled and line_numbers(log, 180) == list(range(1, 201))
    if set(kept.values()) != {REPEATS}:
        return f"{end}: only {kept} of {REPEATS} runs kept every line"
    print(f"ok   {end}: file and stderr kept every line in {REPEATS} of {REPEATS} runs")
    return None


def main() -> int:
    build()
    with ThreadPoolExecutor() as pool:
        checks = [
            pool.submit(blocked_output, "stderr", unread_stderr),
            pool.submit(blocked_output, "log file", unread_file),
            *(pool.submit(last_line, end) for end in ENDS),
        ]
    failed = [f"FAIL {why}" for check in checks if (why := check.result())]
    print("\n".join([*failed, f"FAIL: {len(failed)} checks" if failed else "PASS"]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
