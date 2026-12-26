#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""rlctl.py: drives RecompLauncher through its own test control (docs/TEST-CONTROL.md in the launcher's repo).
Python's standard library only, for Windows, Linux and macOS.

  rlctl.py start <state folder> <launcher program> [--home DIR] [--library DIR] [--api URL] [--env NAME=VALUE]...
                 [--first-run]          starts the launcher and waits until its window answers
  rlctl.py call  <state folder> <tool> [JSON]     one tool, prints its answer
  rlctl.py snap  <state folder> [--text]          what is on screen, short: page, headings, messages, buttons
  rlctl.py click <state folder> <label prefix>    first enabled match
  rlctl.py pick  <state folder> <setting> <choice>
  rlctl.py wait  <state folder> <seconds> <text>...   until any text appears
  rlctl.py press <state folder> <button>...       controller buttons, one after another ("down*3" repeats)
  rlctl.py shot  <state folder> <file.png> [--screen]   Windows only
  rlctl.py stop  <state folder>

--home gives the launcher a data folder of its own on Linux and macOS (HOME and the XDG folders). Windows takes the
folder from the system, so use Windows Sandbox there for a clean start. The state folder keeps the port, the token
and the process id."""

import argparse
import base64
import json
import os
import secrets
import signal
import socket
import subprocess
import sys
import time
import urllib.request
from pathlib import Path


def state(folder):
    return json.loads((Path(folder) / "rlctl.json").read_text())


class Control:
    def __init__(self, port, token):
        self.url, self.token, self.sid = f"http://127.0.0.1:{port}/mcp", token, None

    def _post(self, body, timeout):
        request = urllib.request.Request(self.url, data=json.dumps(body).encode(), method="POST")
        request.add_header("Content-Type", "application/json")
        request.add_header("Accept", "application/json, text/event-stream")
        request.add_header("Authorization", "Bearer " + self.token)
        if self.sid:
            request.add_header("Mcp-Session-Id", self.sid)
        with urllib.request.urlopen(request, timeout=timeout) as answer:
            raw = answer.read().decode()
            self.sid = answer.headers.get("Mcp-Session-Id") or self.sid
        if raw.startswith(("event:", "data:")):
            raw = "\n".join(l[5:].strip() for l in raw.splitlines() if l.startswith("data:"))
        return json.loads(raw) if raw.strip() else None

    def call(self, tool, args=None, timeout=130):
        if not self.sid:
            self._post(
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "protocolVersion": "2025-06-18",
                        "capabilities": {},
                        "clientInfo": {"name": "rlctl", "version": "1"},
                    },
                },
                30,
            )
            try:
                self._post({"jsonrpc": "2.0", "method": "notifications/initialized"}, 30)
            except Exception:
                pass
        got = self._post(
            {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": {"name": tool, "arguments": args or {}},
            },
            timeout,
        )
        if "error" in got:
            raise RuntimeError(json.dumps(got["error"]))
        content = got["result"].get("content", [])
        if got["result"].get("isError"):
            raise RuntimeError("".join(c.get("text", "") for c in content))
        for c in content:
            if c.get("type") == "image":
                return base64.b64decode(c["data"])
        text = "".join(c.get("text", "") for c in content if c.get("type") == "text")
        try:
            return json.loads(text)
        except ValueError:
            return text


def start(a):
    folder = Path(a.state)
    folder.mkdir(parents=True, exist_ok=True)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    token = secrets.token_hex(16)
    env = dict(
        os.environ, RECOMPLAUNCHER_TEST_CONTROL=token, RECOMPLAUNCHER_TEST_CONTROL_PORT=str(port)
    )
    if a.api:
        env["RL_API"] = a.api
    for pair in a.env:
        name, _, value = pair.partition("=")
        env[name] = value
    if a.home:
        home = Path(a.home).resolve()
        home.mkdir(parents=True, exist_ok=True)
        env.update(
            HOME=str(home),
            XDG_CONFIG_HOME=f"{home}/.config",
            XDG_DATA_HOME=f"{home}/.local/share",
            XDG_CACHE_HOME=f"{home}/.cache",
            XDG_STATE_HOME=f"{home}/.local/state",
        )
        data = home / (
            "Library/Application Support" if sys.platform == "darwin" else ".local/share"
        )
        library = data / "com.recomplauncher.app" / "library.json"
        if not a.first_run and not library.exists():
            # past the welcome steps, as at a player's second start; the same file the launcher's own start check writes
            games = Path(a.library or home / "Recomp Library")
            games.mkdir(parents=True, exist_ok=True)
            library.parent.mkdir(parents=True, exist_ok=True)
            library.write_text(
                json.dumps(
                    {
                        "format": 4,
                        "installed": {},
                        "settings": {
                            "library_dir": str(games),
                            "setup_done": True,
                            "asked_location": True,
                            "data_asked": True,
                        },
                    }
                )
            )
    log = open(folder / "launcher-output.txt", "ab")
    extra = {"creationflags": 0x00000200} if os.name == "nt" else {"start_new_session": True}
    process = subprocess.Popen(
        [a.program],
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        **extra,
    )
    (folder / "rlctl.json").write_text(
        json.dumps({"port": port, "token": token, "pid": process.pid})
    )
    control, end = Control(port, token), time.time() + 120
    while time.time() < end:
        if process.poll() is not None:
            sys.exit(
                f"the launcher closed by itself with code {process.returncode}, see launcher-output.txt"
            )
        try:
            status = control.call("launcher_status", timeout=10)
            drawn = control.call(
                "ui_eval",
                {"code": "return (document.getElementById('main')||{dataset:{}}).dataset.v||''"},
                25,
            )
            if drawn or a.first_run:
                print(json.dumps(status))
                return
        except Exception:
            pass
        time.sleep(1)
    sys.exit("the window never answered in 120 s")


def elements(snapshot):
    return snapshot.get("elements") or snapshot.get("items") or []


def click(control, label):
    for item in elements(control.call("ui_snapshot")):
        if not item.get("disabled") and item.get("label", "").startswith(label):
            control.call("ui_click", {"ref": item["ref"]})
            return item["label"]
    sys.exit(f"no enabled element starting with {label!r}")


def pick(control, setting, choice):
    # The first click may scroll the row into view and close the list.
    for _ in range(3):
        click(control, setting + ":")
        options = [e for e in elements(control.call("ui_snapshot")) if e.get("role") == "option"]
        for option in options:
            if option.get("label") == choice and not option.get("disabled"):
                control.call("ui_click", {"ref": option["ref"]})
                return
        if options:
            break
    sys.exit(f"no choice {choice!r} for {setting!r}")


def wait(control, seconds, texts):
    end = time.monotonic() + seconds
    while (left := end - time.monotonic()) > 0:
        snapshot = control.call("ui_snapshot", {"text": True}, timeout=left)
        screen = [snapshot.get("text", ""), *(e.get("label", "") for e in elements(snapshot))]
        for text in texts:
            if any(text in line for line in screen):
                return text
        time.sleep(min(0.5, left))
    sys.exit(f"did not see {texts} in {seconds} s")


def short(value, text):
    keep = (
        ("page", "front", "title", "heading", "headings", "messages", "text")
        if text
        else ("page", "front", "title", "heading", "headings", "messages")
    )
    if not isinstance(value, dict):
        return str(value)
    lines = [f"{k}: {json.dumps(value[k], ensure_ascii=False)}" for k in keep if value.get(k)]
    for item in elements(value):
        lines.append(json.dumps(item, ensure_ascii=False)[:220])
    return "\n".join(lines) or json.dumps(value, ensure_ascii=False)[:4000]


def main():
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    s = p.add_subparsers(dest="command", required=True)
    q = s.add_parser("start")
    (
        q.add_argument("state"),
        q.add_argument("program"),
        q.add_argument("--home"),
        q.add_argument("--library"),
    )
    (
        q.add_argument("--api"),
        q.add_argument("--env", action="append", default=[]),
        q.add_argument("--first-run", action="store_true"),
    )
    q = s.add_parser("call")
    q.add_argument("state"), q.add_argument("tool"), q.add_argument("args", nargs="?", default="{}")
    q = s.add_parser("snap")
    q.add_argument("state"), q.add_argument("--text", action="store_true")
    q = s.add_parser("click")
    q.add_argument("state"), q.add_argument("label")
    q = s.add_parser("pick")
    q.add_argument("state"), q.add_argument("setting"), q.add_argument("choice")
    q = s.add_parser("wait")
    q.add_argument("state"), q.add_argument("seconds", type=float), q.add_argument("texts", nargs="+")
    q = s.add_parser("press")
    q.add_argument("state"), q.add_argument("buttons", nargs="+")
    q = s.add_parser("shot")
    q.add_argument("state"), q.add_argument("file"), q.add_argument("--screen", action="store_true")
    q = s.add_parser("stop")
    q.add_argument("state")
    a = p.parse_args()
    if a.command == "start":
        return start(a)
    info = state(a.state)
    control = Control(info["port"], info["token"])
    if a.command == "call":
        got = control.call(a.tool, json.loads(a.args))
        print(got if isinstance(got, str) else json.dumps(got, indent=1, ensure_ascii=False))
    elif a.command == "snap":
        print(short(control.call("ui_snapshot", {"text": a.text}), a.text))
    elif a.command == "click":
        print("clicked", click(control, a.label))
    elif a.command == "pick":
        pick(control, a.setting, a.choice)
        print(f"{a.setting}: {a.choice}")
    elif a.command == "wait":
        print("saw", wait(control, a.seconds, a.texts))
    elif a.command == "press":
        for button in a.buttons:
            name, _, times = button.partition("*")
            print(
                json.dumps(
                    control.call("controller_press", {"button": name, "times": int(times or 1)})
                )
            )
    elif a.command == "shot":
        Path(a.file).write_bytes(control.call("screenshot", {"screen": a.screen}))
        print(a.file)
    else:
        try:
            os.killpg(info["pid"], signal.SIGTERM) if os.name != "nt" else subprocess.run(
                ["taskkill", "/PID", str(info["pid"]), "/T", "/F"], check=False, capture_output=True
            )
        except ProcessLookupError:
            pass
        print("stopped")


if __name__ == "__main__":
    main()
