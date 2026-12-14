#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
r"""Asks a running recomp game for its state. The game listens when it starts with XBE_BRIDGE=1.

  uv run tools/xbe-drive.py status [--game NAME] [--pid N]
  uv run tools/xbe-drive.py log [--since N] [--game NAME] [--pid N]

The game's JSON goes to stdout. A failure writes {"error": ...} to stderr and exits with 1. Each
running game has a session file in ~/.xbe-drive/sessions (%LOCALAPPDATA%\xbe-drive\sessions on
Windows). A file whose port refuses a connection is stale: it is left in place and listed in the
field "stale".
"""

import argparse
import json
import os
import socket
import sys
from pathlib import Path

TIMEOUT_S = 5
SESSION_FIELDS = {"game": str, "pid": int, "port": int, "token": str}


class DriveError(Exception):
    def __init__(self, message, stale=()):
        super().__init__(message)
        self.stale = list(stale)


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


def ask(session, words):
    line = " ".join([session["token"], *words]) + "\n"
    where = f"{session['game']} pid {session['pid']}"
    try:
        with socket.create_connection(("127.0.0.1", session["port"]), timeout=TIMEOUT_S) as conn:
            conn.sendall(line.encode())
            chunks = []
            while chunk := conn.recv(65536):
                chunks.append(chunk)
    except OSError as error:
        raise DriveError(f"{where} did not answer: {error}") from error
    try:
        reply = json.loads(b"".join(chunks))
    except ValueError as error:
        raise DriveError(f"{where} answered something that is not JSON: {error}") from error
    if not isinstance(reply, dict):
        raise DriveError(f"{where} answered something that is not a JSON object")
    if "error" in reply:
        raise DriveError(f"{where}: {reply['error']}")
    return reply


def main():
    common = Parser(add_help=False)
    common.add_argument("--game", help="only the sessions of this game (the log prefix)")
    common.add_argument("--pid", type=int, help="only the session of this process")
    parser = Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status", parents=[common], help="game, pid, uptime, frames, renderer, log")
    log = commands.add_parser("log", parents=[common], help="the log lines after sequence --since")
    log.add_argument(
        "--since", type=int, default=0, help="the next of the previous reply (default 0)"
    )
    args = parser.parse_args()
    words = ["status"] if args.command == "status" else ["log", str(args.since)]
    stale = []
    try:
        session, stale = choose(args.game, args.pid)
        reply = ask(session, words)
    except DriveError as error:
        failure = {"error": str(error)}
        if error.stale or stale:
            failure["stale"] = [str(path) for path in error.stale or stale]
        fail(failure)
    if stale:
        reply["stale"] = [str(path) for path in stale]
    print(json.dumps(reply))


if __name__ == "__main__":
    main()
