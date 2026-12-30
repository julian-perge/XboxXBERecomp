#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
r"""Asks a running recomp game (started with XBE_BRIDGE=1) for its state and holds its pad.

  uv run tools/xbe-drive.py status [--game NAME] [--pid N]
  uv run tools/xbe-drive.py log [--since N] [--game NAME] [--pid N]
  uv run tools/xbe-drive.py read ADDRESS SIZE
  uv run tools/xbe-drive.py press BUTTONS [--frames N] [--until COND] [--states PATH]
  uv run tools/xbe-drive.py wait --until COND [--frames N] [--states PATH]
  uv run tools/xbe-drive.py frame OUT

status gives cursor as true while SDL shows the mouse cursor and as false while SDL hides it. It is
null before SDL's video starts. On Windows it is always null, because the game's window is not SDL's
there: GetCursorInfo gives that state.

BUTTONS is none or a comma list of a, b, x, y, black, white, lt, rt, up, down, left, right, start,
back, ls and rs. press holds them for N guest frames (default 1), or until COND holds at the end of
a frame; wait holds no button (default 1800 frames). The reply gives the frames held, whether COND
matched and its last value. COND is TYPE@ADDRESS OP NUMBER (TYPE u8, u16, u32, i32 or f32, OP
== != < <= > >=), value:NAME OP NUMBER, or the name of a state in tools/states.toml: the file
--states names, or else the first one found from the current folder up. A condition true before
the first frame still holds the buttons for one frame and reports frames 1.

frame writes the next frame the game presents to OUT as a PNG and prints its path, width and
height. The frame holds the pixels of final.bmp of an F3 capture: the guest's front buffer at the
console's height, as wide as the console's frame plus the side columns of a widened picture. The
gamma ramp, the window's crop and its scaling are not applied. A game that presents no frame for
10 seconds gets the error "no frames", and no file is written.

ADDRESS is hex or a pointer chain of at most 8 reads: [X] is the u32 at X and +HEX adds an offset
after the read, as in u32@[[0x321ca4]+0x4]+0x4570==9. A read that gives 0 or reads outside guest
memory gives no value and no match on that frame, and the press goes on.

A state has type, address and value, and optionally op (default ==) and offsets, a list of hex
offsets. Each offset follows a read of the address so far: address 0x321ca4 with offsets = [0x4,
0x4570] is [[0x321ca4]+0x4]+0x4570.

The game's JSON goes to stdout. A failure writes {"error": ...} to stderr and exits with 1. Each
running game has a session file in ~/.xbe-drive/sessions (%LOCALAPPDATA%\xbe-drive\sessions on
Windows). A file whose port refuses a connection is stale: it is left in place and listed in the
field "stale".
"""

import argparse
import base64
import binascii
import json
import os
import socket
import struct
import sys
import tomllib
import zlib
from pathlib import Path

TIMEOUT_S = 5
PRESS_GRACE_S = 20
FRAMES_PER_S = 30
MAX_FRAMES = 36000
WAIT_FRAMES = 1800
FRAME_WAIT_S = 10
SESSION_FIELDS = {"game": str, "pid": int, "port": int, "token": str}
STATE_TYPES = ("u8", "u16", "u32", "i32", "f32")
OPS = ("==", "!=", "<", "<=", ">", ">=")


class DriveError(Exception):
    def __init__(self, message, stale=(), fields=None):
        super().__init__(message)
        self.stale = list(stale)
        self.fields = fields or {}


class Parser(argparse.ArgumentParser):
    def error(self, message):
        fail({"error": message})


def fail(failure):
    print(json.dumps(failure), file=sys.stderr)
    sys.exit(1)


def sessions_folder():
    if os.name != "nt":
        return Path.home() / ".xbe-drive" / "sessions"
    base = os.environ.get("LOCALAPPDATA")
    if not base:
        raise DriveError("LOCALAPPDATA is not set")
    return Path(base) / "xbe-drive" / "sessions"


def read_session(path):
    try:
        session = json.loads(path.read_text(encoding="utf-8"))
    except OSError, ValueError:
        return None
    if not isinstance(session, dict):
        return None
    if any(type(session.get(name)) is not kind for name, kind in SESSION_FIELDS.items()):
        return None
    return session


def listening(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=TIMEOUT_S):
            return True
    except OSError:
        return False


def choose(game, pid):
    folder = sessions_folder()
    live, stale = [], []
    for path in sorted(folder.glob("*.json")):
        session = read_session(path)
        if session is None:
            stale.append(path)
            continue
        if (game is not None and session["game"] != game) or (
            pid is not None and session["pid"] != pid
        ):
            continue
        if listening(session["port"]):
            live.append(session)
        else:
            stale.append(path)
    if not live:
        raise DriveError(f"no running game in {folder}", stale)
    if len(live) > 1:
        names = ", ".join(f"{s['game']} pid {s['pid']}" for s in live)
        raise DriveError(f"{len(live)} running games ({names}): pass --game or --pid", stale)
    return live[0], stale


def find_states(path):
    if path is not None:
        return Path(path)
    for folder in [Path.cwd(), *Path.cwd().parents]:
        if (folder / "tools" / "states.toml").is_file():
            return folder / "tools" / "states.toml"
    raise DriveError(f"no tools/states.toml in {Path.cwd()} or above it: pass --states")


def condition(text, states_path):
    text = "".join(text.split())
    if any(sign in text for sign in "=!<>"):
        return text
    path = find_states(states_path)
    try:
        states = tomllib.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise DriveError(f"cannot read {path}: {error}") from error
    state = states.get(text)
    if not isinstance(state, dict):
        raise DriveError(f"no state {text} in {path}, known: {', '.join(sorted(states))}")
    kind, address, value = state.get("type"), state.get("address"), state.get("value")
    op = state.get("op", "==")
    offsets = state.get("offsets", [])
    if (
        kind not in STATE_TYPES
        or type(address) is not int
        or not 0 <= address <= 0xFFFFFFFF
        or op not in OPS
        or type(value) not in (int, float)
        or type(offsets) is not list
        or any(type(offset) is not int or not 0 <= offset <= 0xFFFFFFFF for offset in offsets)
    ):
        raise DriveError(
            f"state {text} in {path} needs type ({', '.join(STATE_TYPES)}), address, value"
            f" and optionally op ({' '.join(OPS)}) and offsets (a list of hex offsets)"
        )
    chain = f"0x{address:08x}"
    for offset in offsets:
        chain = f"[{chain}]+0x{offset:x}"
    return f"{kind}@{chain}{op}{value}"


def ask(session, words, timeout=TIMEOUT_S):
    line = " ".join([session["token"], *words]) + "\n"
    where = f"{session['game']} pid {session['pid']}"
    try:
        with socket.create_connection(("127.0.0.1", session["port"]), timeout=TIMEOUT_S) as conn:
            conn.settimeout(timeout)
            conn.sendall(line.encode())
            chunks = []
            while chunk := conn.recv(65536):
                chunks.append(chunk)
    except OSError as error:
        raise DriveError(f"{where} did not answer: {error}") from error
    if not chunks:
        raise DriveError(f"{where} closed the connection without an answer")
    try:
        reply = json.loads(b"".join(chunks))
    except ValueError as error:
        raise DriveError(f"{where} answered something that is not JSON: {error}") from error
    if not isinstance(reply, dict):
        raise DriveError(f"{where} answered something that is not a JSON object")
    if "error" in reply:
        fields = {name: value for name, value in reply.items() if name != "error"}
        raise DriveError(f"{where}: {reply['error']}", fields=fields)
    return reply


def png(width, height, bgra):
    rgb = bytearray(width * height * 3)
    rgb[0::3] = bgra[2::4]
    rgb[1::3] = bgra[1::4]
    rgb[2::3] = bgra[0::4]
    stride = width * 3
    rows = b"".join(b"\0" + rgb[y * stride : (y + 1) * stride] for y in range(height))

    def chunk(kind, data):
        return (
            struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        )

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(rows))
        + chunk(b"IEND", b"")
    )


def save_frame(reply, out):
    width, height = reply.get("width"), reply.get("height")
    try:
        bgra = base64.b64decode(reply.get("bgra", ""), validate=True)
    except binascii.Error, TypeError:
        bgra = b""
    if type(width) is not int or type(height) is not int or len(bgra) != width * height * 4:
        raise DriveError("the frame in the reply does not match its width and height")
    try:
        out.write_bytes(png(width, height, bgra))
    except OSError as error:
        raise DriveError(f"cannot write {out}: {error}") from error
    return {"path": str(out), "width": width, "height": height}


def main():
    common = Parser(add_help=False)
    common.add_argument("--game", help="only the sessions of this game (the log prefix)")
    common.add_argument("--pid", type=int, help="only the session of this process")
    parser = Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser(
        "status", parents=[common], help="game, pid, uptime, frames, renderer, cursor, log"
    )
    log = commands.add_parser("log", parents=[common], help="the log lines after sequence --since")
    log.add_argument(
        "--since", type=int, default=0, help="the next of the previous reply (default 0)"
    )
    read = commands.add_parser("read", parents=[common], help="SIZE bytes of guest memory")
    read.add_argument("address", help="hex guest address")
    read.add_argument("size", type=int, help="1 to 4096")
    press = commands.add_parser("press", parents=[common], help="hold BUTTONS for frames")
    press.add_argument("buttons", help="none or a comma list such as a,up")
    press.add_argument("--frames", type=int, default=1, help="1 to 36000 (default 1)")
    press.add_argument("--until", help="stop at the first frame this condition holds")
    press.add_argument("--states", help="the states.toml that names conditions")
    wait = commands.add_parser("wait", parents=[common], help="wait frames until a condition")
    wait.add_argument("--until", required=True, help="the condition or state name")
    wait.add_argument("--frames", type=int, default=WAIT_FRAMES, help="1 to 36000 (default 1800)")
    wait.add_argument("--states", help="the states.toml that names conditions")
    frame = commands.add_parser("frame", parents=[common], help="the next frame as a PNG")
    frame.add_argument("out", help="the PNG file to write")
    args = parser.parse_args()
    timeout = TIMEOUT_S
    stale = []
    try:
        match args.command:
            case "status":
                words = ["status"]
            case "log":
                words = ["log", str(args.since)]
            case "read":
                words = ["read", args.address, str(args.size)]
            case "press":
                words = ["press", args.buttons, str(args.frames)]
            case "wait":
                words = ["wait", str(args.frames)]
            case "frame":
                words = ["frame"]
                timeout = FRAME_WAIT_S + PRESS_GRACE_S
        if args.command in ("press", "wait"):
            if args.until is not None:
                words += ["until", condition(args.until, args.states)]
            timeout = min(max(args.frames, 0), MAX_FRAMES) / FRAMES_PER_S + PRESS_GRACE_S
        session, stale = choose(args.game, args.pid)
        reply = ask(session, words, timeout)
        if args.command == "frame":
            reply = save_frame(reply, Path(args.out).absolute())
    except DriveError as error:
        failure = {"error": str(error), **error.fields}
        if error.stale or stale:
            failure["stale"] = [str(path) for path in error.stale or stale]
        fail(failure)
    if stale:
        reply["stale"] = [str(path) for path in stale]
    print(json.dumps(reply))


if __name__ == "__main__":
    main()
