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
import time
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if os.name == "nt":
    import _winapi

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "log"
WINDOWS = os.name == "nt"
ENV = {**os.environ, "XBE_BRIDGE": "1"}
HOST = OUT / ("host.exe" if WINDOWS else "host")
WAIT_S = 5
REPEATS = 10
ENDS = ["return", "exit", "segv", "abort", *(["heap", "heap_in_bridge"] if WINDOWS else [])]

Reader = Callable[[], bytes]


def visual_studio_env() -> dict[str, str]:
    vswhere = (
        Path(os.environ["PROGRAMFILES(X86)"])
        / "Microsoft Visual Studio"
        / "Installer"
        / "vswhere.exe"
    )
    tools = "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
    query = ["-latest", "-products", "*", "-requires", tools, "-property", "installationPath"]
    folder = subprocess.check_output([vswhere, *query], text=True).strip()
    vcvars = Path(folder) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    listed = subprocess.check_output(f'"{vcvars}" >nul && set', shell=True, text=True)
    return dict(line.split("=", 1) for line in listed.splitlines() if "=" in line)


def build() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    flags = ["-std=c++20", "-O1", "-g", "-DNDEBUG", "-Wall", "-Wextra"]
    flags += (
        ["--target=x86_64-pc-windows-msvc", "-D_CRT_SECURE_NO_WARNINGS"]
        if WINDOWS
        else ["-pthread"]
    )
    sources = [HERE / "host.cpp", REPO / "runtime" / "core" / "log.cpp"]
    subprocess.run(
        ["clang++", *flags, "-I", REPO / "runtime", *sources, "-o", HOST],
        env=visual_studio_env() if WINDOWS else None,
        check=True,
    )


def command(folder: str, end: str, lines: int, width: int) -> list[str]:
    return [str(HOST), folder, end, str(lines), str(width)]


def unread_stderr(
    folder: Path, end: str, lines: int, width: int
) -> tuple[subprocess.Popen[bytes], Reader]:
    host = subprocess.Popen(
        command(str(folder), end, lines, width),
        env=ENV,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return host, host.stderr.read


def unread_file(
    folder: Path, end: str, lines: int, width: int
) -> tuple[subprocess.Popen[bytes], Reader]:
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
        command(logs, end, lines, width), env=ENV, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL
    )
    return host, lambda: b"".join(iter(part, b""))


def log_while_blocked(
    open_unread: Callable, end: str, lines: int, width: int
) -> tuple[bool, bytes]:
    with tempfile.TemporaryDirectory(dir=OUT, ignore_cleanup_errors=True) as folder:
        host, read = open_unread(Path(folder), end, lines, width)
        stuck = threading.Timer(3 * WAIT_S, host.kill)
        stuck.start()
        written = threading.Event()
        threading.Thread(
            target=lambda: host.stdout.readline() and written.set(), daemon=True
        ).start()
        went_on = written.wait(WAIT_S)
        time.sleep(0.5)
        log = read()
        host.wait(WAIT_S)
        stuck.cancel()
        return went_on, log


def line_numbers(log: bytes, width: int) -> list[int]:
    return [int(n) for n in re.findall(rb"\] line (\d+) x{%d}\r?\n" % width, log)]


def blocked_output(name: str, open_unread: Callable, end: str) -> str | None:
    went_on, log = log_while_blocked(open_unread, end, 4000, 180)
    if not went_on:
        return f"{name} blocked, then {end}: the logging thread still waited after {WAIT_S} s"
    if line_numbers(log, 180) != list(range(1, 4001)):
        return f"{name} blocked, then {end}: the 4000 lines did not arrive complete and in order"
    print(f"ok   {name} blocked, then {end}: the thread went on and 4000 of 4000 lines arrived")
    return None


def full_queue() -> str | None:
    lines, width = 4000, 4000
    went_on, log = log_while_blocked(unread_stderr, "return", lines, width)
    kept = line_numbers(log, width)
    lost = sum(int(n) for n in re.findall(rb"^log: (\d+) lines lost", log, re.MULTILINE))
    if not went_on or not lost or kept != list(range(1, lines - lost + 1)):
        return f"full queue: {len(kept)} lines kept and {lost} reported lost, of {lines}"
    print(f"ok   full queue: {len(kept)} lines kept, {lost} reported lost, of {lines}")
    return None


def last_line(end: str) -> str | None:
    kept = {"file": 0, "stderr": 0}
    for _ in range(REPEATS):
        with tempfile.TemporaryDirectory(dir=OUT) as folder:
            try:
                host = subprocess.run(
                    command(folder, end, 200, 180),
                    capture_output=True,
                    check=False,
                    env=ENV,
                    timeout=WAIT_S,
                )
            except subprocess.TimeoutExpired:
                return f"{end}: the host still ran after {WAIT_S} s"
            logs = {"file": (Path(folder) / "test.log").read_bytes(), "stderr": host.stderr}
        if (host.returncode == 0) != (end in ("return", "exit")):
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
            *(pool.submit(blocked_output, "stderr", unread_stderr, end) for end in ENDS),
            *(pool.submit(blocked_output, "log file", unread_file, end) for end in ENDS),
            pool.submit(full_queue),
            *(pool.submit(last_line, end) for end in ENDS),
        ]
    failed = [f"FAIL {why}" for check in checks if (why := check.result())]
    print("\n".join([*failed, f"FAIL: {len(failed)} checks" if failed else "PASS"]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
