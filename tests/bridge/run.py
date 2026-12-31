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
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OUT = REPO / "out" / "bridge"
WINDOWS = os.name == "nt"
CLIENT = OUT / ("recomp.exe" if WINDOWS else "recomp")
RING = 4096
PAGE = 1000
WAIT_S = 10
FLAG = "0x12000"
HOLD_FOR_FLAG = 7
FRAME_SIZE = (3, 2)
FRAME_RGB = [(i * 40 + 3, i * 40 + 2, i * 40 + 1) for i in range(6)]
FRAME_CAP_S = 10
DRIP_S = 5
DRIP_CAP_S = 3
ALL_BUTTONS = "a,b,x,y,black,white,lt,rt,up,down,left,right,start,back,ls,rs"
STATES = """\
[flag_set]
type = "u8"
address = 0x00012000
value = 1

[flag_clear]
type = "u8"
address = 0x12000
op = "!="
value = 1

[broken]
type = "u64"
address = 0x12000
value = 1

[chain]
type = "u32"
address = 0x14000
offsets = [0x4, 0x8]
value = 42

[bad_offsets]
type = "u32"
address = 0x14000
offsets = 4
value = 42
"""
CONDITIONS = [
    ("i32@0x13000==-5", True, -5),
    ("u32@13000>4294967290", True, 4294967291),
    ("u16@0x13000==65531", True, 65531),
    ("f32@0x13004>=1.5", True, 1.5),
    ("f32@0x13004<1.5", False, 1.5),
    ("f32@0x1300c==0.1", True, 0.100000001),
    ("f32@0x1300c!=0.1", False, 0.100000001),
    ("f32@0x1300c==0.100000001", True, 0.100000001),
    ("f32@0x13010==3.40282347e+38", True, 3.40282347e38),
    ("u32@0x13008<=2309737967", True, 2309737967),
    ("u16@0x13008!=52719", False, 52719),
    ("u8@0x13008>239", False, 239),
    ("value:a_frames==0", True, 0),
    ("value:nosuch==0", False, None),
    ("u8@0x0==0", False, None),
]
CHAINS = [
    ("u32@[[0x14000]+0x4]+0x8==42", True, 42),
    ("u32@[0x14010]+0x10000==50462976", False, None),
    ("u32@[[0x14020]+0x4]+0x8==42", False, None),
    ("u32@[0x0]==0", False, None),
    ("u32@[0x14030]+0xffffffff==0", False, None),
    ("u32@[[[[[[[[0x14030]]]]]]]]==81968", True, 81968),
]
BAD_PRESSES = [
    ("press q 5", "bad buttons q"),
    ("press a, 5", "bad buttons a,"),
    ("press a 0", "bad frames 0, 1 to 36000"),
    ("press a 36001", "bad frames 36001, 1 to 36000"),
    ("press a 5 until", "usage: press <buttons> <frames> [until <condition>]"),
    ("press a 5 when u8@0x0==0", "usage: press <buttons> <frames> [until <condition>]"),
    ("wait 5", "usage: wait <frames> until <condition>"),
    ("press a 5 until u64@0x10==1", "bad condition u64@0x10==1"),
    ("press a 5 until u8@0x10=1", "bad condition u8@0x10=1"),
    ("press a 5 until u8@0x10==nan", "bad condition u8@0x10==nan"),
    ("press a 5 until f32@0x10==1e39", "bad condition f32@0x10==1e39"),
    ("press a 5 until f32@0x10==-1e39", "bad condition f32@0x10==-1e39"),
    ("press a 5 until u8@0x123456789==1", "bad condition u8@0x123456789==1"),
    ("press a 5 until value:==1", "bad condition value:==1"),
    *(
        (f"press a 5 until {text}", f"bad condition {text}")
        for text in (
            "u32@[[[[[[[[[0x14030]]]]]]]]]==0",
            "u8@[0x10==1",
            "u8@0x10]==1",
            "u8@[0x10]]==1",
            "u8@[0x10]+==1",
            "u8@[0x10]0x4==1",
            "u8@[]==1",
            "u8@0x10+0x4==1",
            "u8@[0x10]+0x123456789==1",
        )
    ),
]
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
    client = ["blood", "--frozen", "build", "recomp.main", "-o", str(CLIENT)]
    if subprocess.run(client, cwd=REPO, check=False).returncode:
        die("the client did not build")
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

    def seen(self):
        self.proc.stdin.write("seen\n")
        self.proc.stdin.flush()
        line = self.lines.get(timeout=WAIT_S)
        self.expect("ok")
        fields = dict(part.split("=") for part in line.split())
        return {
            "held": fields["held"] == "1",
            "buttons": int(fields["buttons"], 16),
            "analog": fields["analog"],
            "held_frames": int(fields["held_frames"]),
        }

    def wait_for(self, ready):
        deadline = time.monotonic() + WAIT_S
        while not ready(pad := self.seen()) and time.monotonic() < deadline:
            time.sleep(0.01)
        return pad

    def quit(self):
        self.proc.stdin.close()
        return self.proc.wait(timeout=WAIT_S)

    def kill(self):
        self.proc.kill()
        self.proc.wait(timeout=WAIT_S)


def start_drive(env, *args, cwd=None):
    return subprocess.Popen(
        [str(CLIENT), "bridge", *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=env,
        cwd=cwd,
    )


def finish_drive(proc):
    out, err = proc.communicate(timeout=60)
    if proc.returncode == 0:
        return 0, json.loads(out)
    try:
        return proc.returncode, json.loads(err)
    except ValueError:
        return proc.returncode, {"error": "not JSON: " + err}


def drive(env, *args, cwd=None):
    return finish_drive(start_drive(env, *args, cwd=cwd))


def read_reply(conn):
    chunks = []
    while chunk := conn.recv(65536):
        chunks.append(chunk)
    return json.loads(b"".join(chunks))


def raw(port, data):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as conn:
            conn.sendall(data)
            return read_reply(conn)
    except OSError as error:
        return {"error": f"no answer: {error}"}


def refused(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5):
            return False
    except OSError:
        return True


def session_files(folder):
    return sorted(folder.glob("*")) if folder.exists() else []


def unfiltered(kind, row, above):
    """One row of RGB without its PNG filter (https://www.w3.org/TR/png-3/#9Filters)."""
    out = bytearray()
    for i, byte in enumerate(row):
        a, b = out[i - 3] if i >= 3 else 0, above[i]
        c = above[i - 3] if i >= 3 else 0
        nearest = min((abs(b - c), 0, a), (abs(a - c), 1, b), (abs(a + b - 2 * c), 2, c))[2]
        out.append((byte + (0, a, b, (a + b) // 2, nearest)[kind]) & 0xFF)
    return bytes(out)


def png_pixels(path):
    data = path.read_bytes()
    chunks, at = {}, 8
    while at < len(data):
        (size,) = struct.unpack_from(">I", data, at)
        kind = data[at + 4 : at + 8].decode()
        chunks[kind] = chunks.get(kind, b"") + data[at + 8 : at + 8 + size]
        at += 12 + size
    width, height, depth, color = struct.unpack_from(">IIBB", chunks["IHDR"])
    rows = zlib.decompress(chunks["IDAT"])
    stride = 1 + width * 3
    if data[:8] != b"\x89PNG\r\n\x1a\n" or (depth, color) != (8, 2):
        return None
    flat, above = b"", bytes(stride - 1)
    for y in range(height):
        above = unfiltered(rows[y * stride], rows[y * stride + 1 : (y + 1) * stride], above)
        flat += above
    rgb = [tuple(flat[i : i + 3]) for i in range(0, len(flat), 3)]
    return (width, height), rgb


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
    check("log with a bad sequence", reply == {"error": "bad sequence abc"}, reply)
    reply = raw(port, b"x" * 5000)
    error = "request longer than 4096 bytes"
    check("request longer than 4 KiB", reply == {"error": error}, reply)
    reply = raw(port, token.encode() + b" status\r\n")
    check("status after the bad requests", reply.get("host") == "bridge test", reply)


def drip(conn, first):
    ends = time.monotonic() + DRIP_S
    try:
        with conn:
            conn.sendall(first)
            while time.monotonic() < ends:
                time.sleep(0.2)
                conn.sendall(b"x")
    except OSError:
        return


def start_drip(port, first):
    conn = socket.create_connection(("127.0.0.1", port), timeout=WAIT_S)
    threading.Thread(target=drip, args=(conn, first), daemon=True).start()


def check_slow_client(exe, env, folder):
    for name, first in (("request", b"x"), ("drain", b"x\n")):
        host = Host(exe, env, f"slow-{name}")
        path = folder / f"slow-{name}-{host.pid}.json"
        session = json.loads(path.read_text(encoding="utf-8"))
        port, token = session["port"], session["token"]
        start_drip(port, first)
        asked = time.monotonic()
        reply = raw(port, f"{token} status\n".encode())
        took = time.monotonic() - asked
        check(
            f"slow {name}: the next client gets its answer within {DRIP_CAP_S} s",
            reply.get("pid") == host.pid and took < DRIP_CAP_S,
            (took, reply),
        )
        start_drip(port, first)
        time.sleep(0.3)
        asked = time.monotonic()
        host.send("stop")
        took = time.monotonic() - asked
        check(f"slow {name}: Stop ends within {DRIP_CAP_S} s", took < DRIP_CAP_S, took)
        check(f"slow {name}: host exits 0", host.quit() == 0)


def check_read(env, pid):
    code, reply = drive(env, "read", "0x10010", "8", "--pid", pid)
    expected = {"address": "0x00010010", "bytes": "1011121314151617"}
    check("read 8 bytes", (code, reply) == (0, expected), reply)
    code, reply = drive(env, "read", "10000", "4096", "--pid", pid)
    whole = bytes(i & 0xFF for i in range(4096)).hex()
    check("read 4096 bytes", code == 0 and reply.get("bytes") == whole, reply.get("error"))
    for address, size in (("0", "4"), ("1fffc", "8"), ("ffffffff", "2")):
        code, reply = drive(env, "read", address, size, "--pid", pid)
        check(
            f"read {address} {size}: unreadable",
            code == 1 and reply["error"].endswith(": unreadable"),
            reply,
        )
    for address, size in (("10000", "0"), ("10000", "4097"), ("xyz", "4"), ("123456789", "4")):
        code, reply = drive(env, "read", address, size, "--pid", pid)
        check(f"read {address} {size}: usage", code == 1 and "usage: read" in reply["error"], reply)


def check_frames(env, host):
    pid = str(host.pid)
    for frames in ("-601", "1000000000000"):
        code, reply = drive(env, "press", "a", "--frames", frames, "--pid", pid)
        error = f": bad frames {frames}, 1 to 36000"
        check(f"press {frames} frames: error", code == 1 and reply["error"].endswith(error), reply)

    host.send("reset")
    code, reply = drive(env, "press", "a", "--frames", "10", "--pid", pid)
    check(
        "press 10 frames",
        (code, reply) == (0, {"frames": 10, "matched": True, "value": None}),
        reply,
    )
    pad = host.seen()
    check("press 10 frames: the game saw it held 10 frames", pad["held_frames"] == 10, pad)
    check("press 10 frames: released after", not pad["held"], pad)

    host.send("reset")
    code, reply = drive(
        env, "press", "a", "--frames", "100", "--until", f"u8@{FLAG} == 1", "--pid", pid
    )
    expected = {"frames": HOLD_FOR_FLAG, "matched": True, "value": 1}
    check("press until: stops at the frame the flag is set", (code, reply) == (0, expected), reply)
    pad = host.seen()
    check(
        "press until: the game saw it held that many frames",
        pad["held_frames"] == HOLD_FOR_FLAG,
        pad,
    )

    host.send("reset")
    host.send(f"poke {FLAG} 01")
    code, reply = drive(
        env, "press", "b", "--frames", "50", "--until", f"u8@{FLAG}==1", "--pid", pid
    )
    check(
        "already true: frames 1",
        (code, reply) == (0, {"frames": 1, "matched": True, "value": 1}),
        reply,
    )
    check("already true: held for one frame", host.seen()["held_frames"] == 1)

    host.send("reset")
    code, reply = drive(env, "wait", "--frames", "5", "--until", f"u8@{FLAG}==2", "--pid", pid)
    check(
        "never true: not matched after 5",
        (code, reply) == (0, {"frames": 5, "matched": False, "value": 0}),
        reply,
    )

    host.send("poke 13000 fbffffff0000c03fefcdab89cdcccc3dffff7f7f")
    for text, matched, value in CONDITIONS:
        code, reply = drive(env, "wait", "--frames", "2", "--until", text, "--pid", pid)
        expected = {"frames": 1 if matched else 2, "matched": matched, "value": value}
        check(f"condition {text}", (code, reply) == (0, expected), reply)


def check_chains(env, host):
    pid = str(host.pid)
    host.send("reset")
    for text, matched, value in CHAINS:
        code, reply = drive(env, "wait", "--frames", "2", "--until", text, "--pid", pid)
        expected = {"frames": 1 if matched else 2, "matched": matched, "value": value}
        check(f"chain {text}", (code, reply) == (0, expected), reply)

    host.send("reset")
    client = start_drive(
        env, "wait", "--frames", "600", "--until", "u32@[[0x14010]+0x4]+0x8==42", "--pid", pid
    )
    host.wait_for(lambda pad: pad["held_frames"] >= 3)
    host.send("poke 14010 00410100")
    code, reply = finish_drive(client)
    check(
        "chain with a zero hop: matches once the pointer is set",
        code == 0 and reply["matched"] and reply["value"] == 42 and 3 <= reply["frames"] < 600,
        reply,
    )


def check_overlap(env, host, port, token):
    pid = str(host.pid)
    for request, error in BAD_PRESSES:
        reply = raw(port, f"{token} {request}\n".encode())
        check(f"{request}: error", reply == {"error": error}, reply)

    with socket.create_connection(("127.0.0.1", port), timeout=WAIT_S) as long_press:
        long_press.sendall(f"{token} press {ALL_BUTTONS} 120\n".encode())
        pad = host.wait_for(lambda pad: pad["held"])
        check("every button held", (pad["buttons"], pad["analog"]) == (0xFF, "ff" * 8), pad)
        reply = raw(port, f"{token} press a 1\n".encode())
        check("a second press: busy", reply == {"error": "busy"}, reply)
        reply = raw(port, f"{token} wait 1 until u8@0x0==0\n".encode())
        check("a wait during a press: busy", reply == {"error": "busy"}, reply)
        reply = raw(port, f"{token} frame\n".encode())
        check("a frame during a press: busy", reply == {"error": "busy"}, reply)
        code, reply = drive(env, "status", "--pid", pid)
        check("status during a press", (code, reply.get("pid")) == (0, host.pid), reply)
        code, reply = drive(env, "read", "10000", "2", "--pid", pid)
        check("read during a press", (code, reply.get("bytes")) == (0, "0001"), reply)
        code, _ = drive(env, "log", "--pid", pid)
        check("log during a press", code == 0)
        check("still held after status, read and log", host.seen()["held"])
        reply = read_reply(long_press)
        check(
            "the long press ends", reply == {"frames": 120, "matched": True, "value": None}, reply
        )

    client = start_drive(env, "press", "up,a", "--frames", "600", "--pid", pid)
    pad = host.wait_for(lambda pad: pad["held"])
    check(
        "client to kill: held",
        (pad["held"], pad["buttons"], pad["analog"][:2]) == (True, 1, "ff"),
        pad,
    )
    client.kill()
    client.wait(timeout=WAIT_S)
    check(
        "killed client: the pad is released", not host.wait_for(lambda pad: not pad["held"])["held"]
    )
    code, reply = drive(env, "press", "a", "--pid", pid)
    check(
        "killed client: the next press runs",
        (code, reply) == (0, {"frames": 1, "matched": True, "value": None}),
        reply,
    )


def check_states(env, host, elsewhere):
    pid = str(host.pid)
    with tempfile.TemporaryDirectory() as game:
        states = Path(game) / "tools" / "states.toml"
        states.parent.mkdir()
        states.write_text(STATES, encoding="utf-8")
        below = Path(game) / "a" / "b"
        below.mkdir(parents=True)
        host.send("reset")
        code, reply = drive(
            env, "press", "a", "--frames", "100", "--until", "flag_set", "--pid", pid, cwd=below
        )
        expected = {"frames": HOLD_FOR_FLAG, "matched": True, "value": 1}
        check("state found from a folder below", (code, reply) == (0, expected), reply)
        host.send("reset")
        code, reply = drive(
            env, "press", "a", "--frames", "100", "--until", "flag_set", "--pid", pid, cwd=game
        )
        check("state found from the folder that holds tools", (code, reply) == (0, expected), reply)
        args = [
            "wait",
            "--frames",
            "3",
            "--until",
            "flag_clear",
            "--states",
            str(states),
            "--pid",
            pid,
        ]
        code, reply = drive(env, *args, cwd=elsewhere)
        check(
            "state from --states",
            (code, reply) == (0, {"frames": 3, "matched": False, "value": 1}),
            reply,
        )
        code, reply = drive(env, "wait", "--until", "nosuch", "--pid", pid, cwd=below)
        known = "known: bad_offsets, broken, chain, flag_clear, flag_set"
        check("unknown state", code == 1 and reply["error"].endswith(known), reply)
        code, reply = drive(env, "wait", "--until", "broken", "--pid", pid, cwd=below)
        check("state with a bad type", code == 1 and "needs type" in reply["error"], reply)
        code, reply = drive(
            env, "wait", "--frames", "2", "--until", "chain", "--pid", pid, cwd=below
        )
        check(
            "state with offsets",
            (code, reply) == (0, {"frames": 1, "matched": True, "value": 42}),
            reply,
        )
        code, reply = drive(env, "wait", "--until", "bad_offsets", "--pid", pid, cwd=below)
        check(
            "state with bad offsets",
            code == 1 and "needs type" in reply["error"] and "offsets" in reply["error"],
            reply,
        )
        code, reply = drive(env, "wait", "--until", "flag_set", "--pid", pid, cwd=elsewhere)
        check("no states.toml", code == 1 and "no tools/states.toml" in reply["error"], reply)


def check_native(exe, env):
    host = Host(exe, env, "epsilon", "native")
    pid = str(host.pid)
    code, reply = drive(env, "wait", "--frames", "2", "--until", "value:a_frames==0", "--pid", pid)
    check(
        "no guest memory: a named value works",
        (code, reply) == (0, {"frames": 1, "matched": True, "value": 0}),
        reply,
    )
    for args in (("read", "0x10000", "4"), ("wait", "--until", "u8@0x12000==1")):
        code, reply = drive(env, *args, "--pid", pid)
        check(
            f"no guest memory: {args[0]} gets an error",
            code == 1 and reply["error"].endswith(": no guest memory"),
            reply,
        )
    check("no guest memory: host exits 0", host.quit() == 0)


def check_frame(env, host, port, token, home):
    pid = str(host.pid)
    folder = Path(home) / "frames with spaces é 日本"
    folder.mkdir()
    out = folder / "a frame ü.png"
    code, reply = drive(env, "frame", str(out), "--pid", pid)
    expected = {"path": str(out), "width": FRAME_SIZE[0], "height": FRAME_SIZE[1]}
    check("frame: path, width and height", (code, reply) == (0, expected), reply)
    pixels = png_pixels(out) if out.exists() else None
    check("frame: the PNG holds the picture", pixels == (FRAME_SIZE, FRAME_RGB), pixels)
    code, reply = drive(env, "frame", str(Path(home) / "nosuch" / "x.png"), "--pid", pid)
    check("frame into a missing folder", code == 1 and "cannot write" in reply["error"], reply)
    code, reply = drive(env, "frame", "--pid", pid)
    check("frame without OUT", code == 1 and "out" in reply["error"], reply)
    reply = raw(port, f"{token} frame now\n".encode())
    check("frame with a word after it: usage", reply == {"error": "usage: frame"}, reply)


def watch_drive(client):
    ended = {}

    def wait():
        ended["reply"] = finish_drive(client)
        ended["at"] = time.monotonic()

    waiting = threading.Thread(target=wait)
    waiting.start()
    return waiting, ended


def start_frame_stall(exe, env, folder, home):
    host = Host(exe, env, "epsilon")
    pid = str(host.pid)
    session = json.loads((folder / f"epsilon-{host.pid}.json").read_text(encoding="utf-8"))
    port, token = session["port"], session["token"]
    host.send("frames off")
    out = Path(home) / "stalled frame.png"
    started = time.monotonic()
    waiting, ended = watch_drive(start_drive(env, "frame", str(out), "--pid", pid))
    time.sleep(0.5)
    for words in (["status"], ["read", "10000", "2"], ["log"]):
        asked = time.monotonic()
        code, reply = drive(env, *words, "--pid", pid)
        took = time.monotonic() - asked
        check(
            f"{words[0]} during a frame wait answers at once", code == 0 and took < 2, (took, reply)
        )
    for request in ("frame", "press a 1", "wait 1 until u8@0x0==0"):
        reply = raw(port, f"{token} {request}\n".encode())
        check(f"{request} during a frame wait: busy", reply == {"error": "busy"}, reply)
    return host, waiting, ended, started, out, env


def finish_frame_stall(host, waiting, ended, started, out, env):
    waiting.join()
    code, reply = ended["reply"]
    elapsed = ended["at"] - started
    check(
        "frame without frames: no frames",
        code == 1 and reply["error"].endswith(": no frames"),
        reply,
    )
    check(
        f"frame without frames: ends at the cap of {FRAME_CAP_S} s",
        FRAME_CAP_S <= elapsed < FRAME_CAP_S + 5,
        elapsed,
    )
    check("frame without frames: no file", not out.exists())
    host.send("frames on")
    code, reply = drive(env, "frame", str(out), "--pid", str(host.pid))
    check("frame once frames come back", code == 0 and out.exists(), reply)
    check("frame without frames: host exits 0", host.quit() == 0)


def check_frame_client_gone(exe, env, folder, home):
    host = Host(exe, env, "theta")
    session = json.loads((folder / f"theta-{host.pid}.json").read_text(encoding="utf-8"))
    host.send("frames off")
    client = start_drive(env, "frame", str(Path(home) / "gone.png"), "--pid", str(host.pid))
    time.sleep(0.5)
    client.kill()
    client.wait(timeout=WAIT_S)
    time.sleep(0.2)
    with socket.create_connection(("127.0.0.1", session["port"]), timeout=WAIT_S) as conn:
        conn.sendall(f"{session['token']} frame\n".encode())
        time.sleep(0.2)
        host.send("frames on")
        reply = read_reply(conn)
    check(
        "client killed during a frame wait: the next frame runs",
        (reply.get("width"), reply.get("height")) == FRAME_SIZE,
        {key: value for key, value in reply.items() if key != "bgra"},
    )
    check("client killed during a frame wait: host exits 0", host.quit() == 0)


def lost_game(error):
    texts = ("closed the connection without an answer", "did not answer")
    return not error.startswith("not JSON") and any(text in error for text in texts)


def check_frame_exit(exe, env, folder, home):
    for how in ("quit", "kill"):
        host = Host(exe, env, f"exit-{how}")
        host.send("frames off")
        out = Path(home) / f"exit {how}.png"
        started = time.monotonic()
        client = start_drive(env, "frame", str(out), "--pid", str(host.pid))
        time.sleep(0.5)
        if how == "quit":
            check("game that quits during a frame wait exits 0", host.quit() == 0)
        else:
            host.kill()
            (folder / f"exit-kill-{host.pid}.json").unlink()
        code, reply = finish_drive(client)
        elapsed = time.monotonic() - started
        lost = code == 1 and lost_game(reply["error"])
        check(
            f"game {how} during a frame wait: the client fails at once",
            lost and elapsed < 5,
            (elapsed, reply),
        )
        check(f"game {how} during a frame wait: no file", not out.exists())


def check_no_frames(exe, env):
    host = Host(exe, env, "delta")
    started = time.monotonic()
    client = start_drive(env, "press", "a", "--frames", "60", "--pid", str(host.pid))
    waiting, ended = watch_drive(client)
    host.wait_for(lambda pad: pad["held_frames"] >= 3)
    host.send("frames off")
    return host, waiting, ended, started


def finish_no_frames(host, waiting, ended, started):
    waiting.join()
    code, reply = ended["reply"]
    elapsed = ended["at"] - started
    pad = host.seen()
    ok = code == 1 and reply["error"].endswith(": no frames") and 0 < reply.get("frames", 0) < 60
    check("no frames: error with the frames held", ok, reply)
    check("no frames: ends at the cap of 12 s", 12 <= elapsed < 17, elapsed)
    check("no frames: the pad is released", not pad["held"], pad)
    check("no frames: frames is what the game saw", pad["held_frames"] == reply.get("frames"), pad)
    check("no frames: host exits 0", host.quit() == 0)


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
        check_native(exe, env)
        check_log(env, a)
        check_requests(a_session["port"], a_session["token"])
        stalled = check_no_frames(exe, env)
        frame_stalled = start_frame_stall(exe, env, folder, home)
        check_read(env, str(a.pid))
        check_frames(env, a)
        check_chains(env, a)
        check_overlap(env, a, a_session["port"], a_session["token"])
        check_states(env, a, home)
        check_frame(env, a, a_session["port"], a_session["token"], home)
        check_frame_exit(exe, env, folder, home)
        check_frame_client_gone(exe, env, folder, home)
        check_slow_client(exe, env, folder)
        finish_no_frames(*stalled)
        finish_frame_stall(*frame_stalled)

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
