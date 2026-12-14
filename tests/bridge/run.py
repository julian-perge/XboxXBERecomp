#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import json
import os
import queue
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
CLIENT = REPO / "tools" / "xbe-drive.py"
OUT = REPO / "out" / "bridge"
WINDOWS = os.name == "nt"
RING = 4096
PAGE = 1000
WAIT_S = 10
BAD = "\N{REPLACEMENT CHARACTER}"
SPECIAL = [
    (b'quote " backslash \\ slash /', 'quote " backslash \\ slash /'),
    (b"tab\tbell\x07nul\x00unit\x1fdel\x7f", "tab\tbell\x07nul\x00unit\x1fdel\x7f"),
    (b"inner\nnewline", "inner\nnewline"),
    ("é ü 日本 😀".encode(), "é ü 日本 😀"),
    (b"\xff bad", f"{BAD} bad"),
    (b"cut \xe2\x82", f"cut {BAD}{BAD}"),
    (b"overlong \xc0\xaf", f"overlong {BAD}{BAD}"),
    (b"surrogate \xed\xa0\x80", f"surrogate {BAD}{BAD}{BAD}"),
    (b"crlf\r\n", "crlf"),
]

results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    if not ok:
        print(f"FAIL {name}" + (f": {detail}" if detail else ""))


def die(message):
    sys.exit(f"bridge test: {message}")


def build():
    compiler = shutil.which("clang++")
    if not compiler:
        die("clang++ is not on PATH")
    OUT.mkdir(parents=True, exist_ok=True)
    exe = OUT / ("host.exe" if WINDOWS else "host")
    sources = [HERE / "host.cpp", REPO / "runtime" / "bridge" / "bridge.cpp"]
    command = [compiler, "-std=c++11", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O1"]
    command += ["-I", str(REPO / "runtime"), *map(str, sources), "-o", str(exe)]
    command += ["-lws2_32"] if WINDOWS else ["-pthread"]
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        die("the host did not build")
    return exe


class Host:
    def __init__(self, exe, env, game, mode="on"):
        self.proc = subprocess.Popen(
            [str(exe), game, mode],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
            env=env,
        )
        self.pid = self.proc.pid
        self.lines = queue.Queue()
        threading.Thread(target=self.read, daemon=True).start()
        self.expect("ready")

    def read(self):
        for line in self.proc.stdout:
            self.lines.put(line.strip())
        self.lines.put(None)

    def expect(self, word):
        try:
            line = self.lines.get(timeout=WAIT_S)
        except queue.Empty:
            die(f"host {self.pid} did not say {word}")
        if line != word:
            die(f"host {self.pid} said {line!r} where it should say {word}")

    def send(self, command):
        self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()
        self.expect("ok")

    def quit(self):
        self.proc.stdin.close()
        return self.proc.wait(timeout=WAIT_S)

    def kill(self):
        self.proc.kill()
        self.proc.wait(timeout=WAIT_S)


def drive(env, *args):
    result = subprocess.run(
        [sys.executable, str(CLIENT), *args],
        capture_output=True,
        text=True,
        env=env,
        timeout=60,
        check=False,
    )
    if result.returncode == 0:
        return 0, json.loads(result.stdout)
    try:
        return result.returncode, json.loads(result.stderr)
    except ValueError:
        return result.returncode, {"error": "not JSON: " + result.stderr}


def raw(port, data):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as conn:
        conn.sendall(data)
        chunks = []
        while chunk := conn.recv(65536):
            chunks.append(chunk)
    return json.loads(b"".join(chunks))


def refused(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5):
            return False
    except OSError:
        return True


def session_files(folder):
    return sorted(folder.glob("*")) if folder.exists() else []


def check_session_file(folder, host, game):
    path = folder / f"{game}-{host.pid}.json"
    check(f"{game}: session file {path.name} exists", path.exists())
    if not path.exists():
        return path, {}
    session = json.loads(path.read_text(encoding="utf-8"))
    check(
        f"{game}: session fields",
        set(session) == {"game", "pid", "port", "token", "started"},
        session,
    )
    check(
        f"{game}: session game and pid",
        (session.get("game"), session.get("pid")) == (game, host.pid),
    )
    check(f"{game}: token", re.fullmatch("[0-9a-f]{32}", str(session.get("token"))), session)
    check(f"{game}: started", abs(session.get("started", 0) - time.time()) < 120, session)
    if not WINDOWS:
        check(f"{game}: mode 0600", path.stat().st_mode & 0o777 == 0o600, oct(path.stat().st_mode))
    return path, session


def check_log(env, host):
    code, reply = drive(env, "log", "--pid", str(host.pid))
    check(
        "log of an empty ring", (code, reply) == (0, {"lines": [], "next": 0, "dropped": 0}), reply
    )
    host.send("add 5")
    code, reply = drive(env, "log", "--pid", str(host.pid))
    expected = [{"seq": n, "text": f"line {n}"} for n in range(1, 6)]
    check("log since 0", (code, reply) == (0, {"lines": expected, "next": 5, "dropped": 0}), reply)
    code, reply = drive(env, "log", "--since", "3", "--pid", str(host.pid))
    check("log since 3", reply == {"lines": expected[3:], "next": 5, "dropped": 0}, reply)
    for since in ("5", "99"):
        code, reply = drive(env, "log", "--since", since, "--pid", str(host.pid))
        check(f"log since {since}", reply == {"lines": [], "next": 5, "dropped": 0}, reply)

    total = 5 + RING + 2000
    host.send(f"add {total - 5}")
    dropped = total - RING
    seen, since, pages = [], 0, 0
    while True:
        code, reply = drive(env, "log", "--since", str(since), "--pid", str(host.pid))
        if code or not reply["lines"]:
            break
        pages += 1
        check(
            f"log page {pages}: at most {PAGE} lines",
            len(reply["lines"]) <= PAGE,
            len(reply["lines"]),
        )
        check(f"log page {pages}: dropped", reply["dropped"] == dropped, reply["dropped"])
        check(f"log page {pages}: next", reply["next"] == reply["lines"][-1]["seq"], reply["next"])
        seen += reply["lines"]
        since = reply["next"]
    expected = [{"seq": n, "text": f"line {n}"} for n in range(dropped + 1, total + 1)]
    check("log across the ring: the newest lines", seen == expected, f"{len(seen)} lines")
    check("log across the ring: pages", pages == -(-RING // PAGE), pages)
    check("log across the ring: last next", since == total, since)

    for data, _ in SPECIAL:
        host.send("text " + data.hex())
    code, reply = drive(env, "log", "--since", str(total), "--pid", str(host.pid))
    texts = [line["text"] for line in reply.get("lines", [])]
    for (data, text), got in zip(SPECIAL, texts + [None] * len(SPECIAL), strict=False):
        check(f"log text {data!r}", got == text, repr(got))


def check_requests(port, token):
    reply = raw(port, b"0" * 32 + b" status\n")
    check("bad token", reply == {"error": "bad token"}, reply)
    reply = raw(port, token.encode() + b" bogus\n")
    check("unknown command", reply == {"error": "unknown command bogus"}, reply)
    reply = raw(port, token.encode() + b" log abc\n")
    check("log with a bad sequence", "error" in reply, reply)
    reply = raw(port, b"x" * 5000)
    check("request longer than 4 KiB", "error" in reply, reply)
    reply = raw(port, token.encode() + b" status\r\n")
    check("status after the bad requests", reply.get("host") == "bridge test", reply)


def main():
    exe = build()
    with tempfile.TemporaryDirectory() as home:
        env = dict(os.environ)
        env["LOCALAPPDATA" if WINDOWS else "HOME"] = home
        folder = Path(home) / ("xbe-drive" if WINDOWS else ".xbe-drive") / "sessions"

        off = Host(exe, env, "off", "off")
        check("off: no session file", session_files(folder) == [], session_files(folder))
        code, reply = drive(env, "status")
        check(
            "off: the client finds no game",
            code == 1 and "no running game" in reply["error"],
            reply,
        )
        check("off: exits 0", off.quit() == 0)

        blocked = dict(env)
        not_a_folder = Path(home) / "file"
        not_a_folder.write_text("", encoding="utf-8")
        blocked["LOCALAPPDATA" if WINDOWS else "HOME"] = str(not_a_folder)
        result = subprocess.run(
            [str(exe), "blocked", "on"], env=blocked, capture_output=True, check=False
        )
        check("no session folder: Start fails", result.returncode == 1, result.returncode)

        a = Host(exe, env, "alpha")
        a_file, a_session = check_session_file(folder, a, "alpha")
        check(
            "no file but the session file", session_files(folder) == [a_file], session_files(folder)
        )
        code, reply = drive(env, "status")
        check(
            "status round trip", (code, reply) == (0, {"host": "bridge test", "pid": a.pid}), reply
        )
        check_log(env, a)
        check_requests(a_session["port"], a_session["token"])

        b = Host(exe, env, "alpha")
        b_file, b_session = check_session_file(folder, b, "alpha")
        check("two hosts: two ports", a_session["port"] != b_session["port"])
        code, reply = drive(env, "status")
        check(
            "two hosts: no choice without --pid",
            code == 1 and "2 running games" in reply["error"],
            reply,
        )
        code, reply = drive(env, "status", "--game", "alpha")
        check("two hosts: --game alpha matches both", code == 1, reply)
        for host in (a, b):
            code, reply = drive(env, "status", "--pid", str(host.pid))
            check(f"two hosts: --pid {host.pid}", (code, reply.get("pid")) == (0, host.pid), reply)
        code, reply = drive(env, "status", "--game", "nosuch")
        check("--game of no session", code == 1 and "no running game" in reply["error"], reply)

        b.send("stop")
        check("stop: session file gone", not b_file.exists())
        check("stop: port closed", refused(b_session["port"]))
        code, reply = drive(env, "status")
        check("stop: the client picks the one left", (code, reply.get("pid")) == (0, a.pid), reply)
        check("stop: host exits 0", b.quit() == 0)

        c = Host(exe, env, "gamma")
        c_file, _ = check_session_file(folder, c, "gamma")
        c.kill()
        check("killed: session file stays", c_file.exists())
        code, reply = drive(env, "status", "--game", "gamma")
        stale = reply.get("stale")
        check("killed: stale, no game", code == 1 and stale == [str(c_file)], reply)
        code, reply = drive(env, "status")
        check("killed: the live one answers", (code, reply.get("pid")) == (0, a.pid), reply)
        check("killed: stale listed beside it", reply.get("stale") == [str(c_file)], reply)
        check("killed: stale file left in place", c_file.exists())
        c_file.unlink()

        check("exit: host exits 0", a.quit() == 0)
        check("exit: session file gone", not a_file.exists())
        check("exit: port closed", refused(a_session["port"]))
        check("no file left", session_files(folder) == [], session_files(folder))

    failed = results.count(False)
    if failed:
        print(f"FAIL: {failed} of {len(results)} checks")
        return 1
    print(f"PASS: {len(results)} checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
