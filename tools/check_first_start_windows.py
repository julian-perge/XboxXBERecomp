# /// script
# requires-python = ">=3.13"
# dependencies = ["pycaw"]
# ///
"""Checks what the first-start build of a Windows release keeps and what it builds again (runtime/app/game_code.cpp).

    uv run tools/check_first_start_windows.py <release> <assets> <exe-name> [--work <folder>]

<release> is a release zip, or a build folder such as out/build/release of a game repo. <assets> is the folder with
the game files. The check stages the release in a new folder, links the game files into it and starts the game seven
times with the sound of this PC muted:

1. a first start, which must compile every file
2. a start with nothing changed, which must build nothing
3. a release that changed only the executable, which must link again and compile nothing
4. a release that changed only compiler/include/cpu/x86_ops.h, which must compile every file again
5. a release that changed both, which must compile every file again
6. a copy of the game's folder that did not keep the file time of the executable, which must build nothing
7. a game's folder whose compiler folder was deleted, which must build nothing and start the game

The changed files of steps 3 to 5 get a file time in 2020, as the files of a release that was packed before the
player built the objects. The exit code is 0 when each step passes.
"""
import _winapi
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
WM_KEYDOWN, VK_ESCAPE = 0x0100, 0x1B
OLD = (1577880000, 1577880000)  # 2020, before any object of this run
EnumWindowsProc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]
kernel32.CloseHandle.argtypes = [wt.HANDLE]


def say(text):
    print(text, flush=True)


def image_of(pid):
    h = kernel32.OpenProcess(0x1000, False, pid)
    if not h:
        return ""
    buf = ctypes.create_unicode_buffer(1024)
    n = wt.DWORD(1024)
    ok = kernel32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n))
    kernel32.CloseHandle(h)
    return buf.value if ok else ""


def windows_of(exe):
    """Visible top-level windows of processes that run exe: (hwnd, class, title)."""
    found = []
    want = str(exe).lower()

    def each(hwnd, _):
        if not user32.IsWindowVisible(hwnd):
            return True
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if image_of(pid.value).lower() != want:
            return True
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, cls, 256)
        title = ctypes.create_unicode_buffer(512)
        user32.GetWindowTextW(hwnd, title, 512)
        found.append((hwnd, cls.value, title.value))
        return True

    user32.EnumWindows(EnumWindowsProc(each), 0)
    return found


def child_texts(hwnd):
    texts = []

    def each(child, _):
        t = ctypes.create_unicode_buffer(4096)
        user32.GetWindowTextW(child, t, 4096)
        if t.value:
            texts.append(t.value)
        return True

    user32.EnumChildWindows(hwnd, EnumWindowsProc(each), 0)
    return texts


class Mute:
    """Mutes the default output device and puts its mute state back."""

    def __enter__(self):
        self.volume = None
        try:
            from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume
            dev = AudioUtilities.GetSpeakers()
            try:
                self.volume = dev.EndpointVolume
            except AttributeError:
                from comtypes import CLSCTX_ALL
                self.volume = ctypes.cast(dev.Activate(IAudioEndpointVolume._iid_, CLSCTX_ALL, None),
                                          ctypes.POINTER(IAudioEndpointVolume))
            self.was = self.volume.GetMute()
            self.volume.SetMute(1, None)
            say(f"mute: on (was {self.was})")
        except Exception as e:
            # a PC with no output device plays no sound either
            if self.volume is not None or ("0x80070490" not in repr(e) and "Element not found" not in repr(e)):
                raise
            say("mute: no default output device")
        return self

    def __exit__(self, *_):
        if self.volume is not None:
            self.volume.SetMute(self.was, None)
            say(f"mute: back to {self.was}")


def stage_release(release, assets, stage, name):
    if release.is_dir():
        stage.mkdir(parents=True)
        shutil.copy2(release / f"{name}.exe", stage)
        for dll in release.glob("*.dll"):
            if dll.stem.lower() != name.lower():
                shutil.copy2(dll, stage)
        shutil.copytree(release / "compiler", stage / "compiler", ignore=shutil.ignore_patterns("work"))
    else:
        stage.mkdir(parents=True)
        with zipfile.ZipFile(release) as z:
            z.extractall(stage)
    link = stage / "assets"
    if link.exists():
        link.rmdir()  # the empty folder of the zip
    _winapi.CreateJunction(str(assets), str(link))


class State:
    """What a start can change: the objects, the code DLLs and their stamps, each with its file time."""

    def __init__(self, stage):
        work = stage / "compiler" / "work"
        self.sources = sorted(p for p in work.glob("*/x86_*.cpp")) if work.exists() else []
        self.objects = {p.relative_to(work).as_posix(): p.stat().st_mtime_ns for p in work.glob("*/*.obj")} if work.exists() else {}
        self.stamps = {p.name: p.read_text() for p in stage.glob("*_built.txt")}
        self.dlls = {p.name: p.stat().st_mtime_ns for p in stage.glob("*.dll") if (stage / f"{p.stem}_built.txt").exists()}

    def compiled_since(self, before):
        return sorted(name for name, when in self.objects.items() if before.objects.get(name) != when)

    def linked_since(self, before):
        return sorted(name for name, when in self.dlls.items() if before.dlls.get(name) != when)


def start(stage, name, timeout=3600):
    """Starts the game and ends it. 'built' when the first-start window came up and reached its ready page, 'no build'
    when the game's own window came up without it, else what went wrong."""
    exe = stage / f"{name}.exe"
    proc = subprocess.Popen([str(exe)], cwd=stage, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    outcome = "timeout"
    saw_build = False
    end = time.time() + timeout
    try:
        while time.time() < end:
            time.sleep(0.5)
            wins = windows_of(exe)
            dialogs = [w for w in wins if w[1] == "#32770"]
            if dialogs:
                outcome = "dialog: " + " / ".join(child_texts(dialogs[0][0]))
                break
            build = [w for w in wins if w[1].endswith("GameCode")]
            if build:
                # Escape leaves the ready page without starting the game. The window ignores it until the build is done.
                saw_build = True
                user32.PostMessageW(build[0][0], WM_KEYDOWN, VK_ESCAPE, 0)
            elif [w for w in wins if w[2]]:
                outcome = "no build"
                break
            if proc.poll() is not None:
                outcome = "built" if saw_build else f"exited with {proc.returncode} and no window"
                break
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
    return outcome


def change(path):
    with open(path, "ab") as f:
        f.write(b"\n// changed by check_first_start_windows.py\n")
    os.utime(path, OLD)


def main():
    args = sys.argv[1:]
    work = None
    if "--work" in args[:-1]:
        at = args.index("--work")
        work = args[at + 1]
        del args[at:at + 2]
    if len(args) != 3:
        sys.exit(__doc__)
    release, assets, name = Path(args[0]).resolve(), Path(args[1]).resolve(), args[2]
    stage = Path(work).resolve() if work else Path(tempfile.mkdtemp(prefix="first-start-")) / "game"
    if stage.exists():
        sys.exit(f"{stage} exists: give a new folder")
    stage_release(release, assets, stage, name)
    say(f"staged {release} in {stage}")
    exe = stage / f"{name}.exe"
    header = stage / "compiler" / "include" / "cpu" / "x86_ops.h"
    failures = 0

    def check(step, ok, text):
        nonlocal failures
        failures += not ok
        say(f"{'PASS' if ok else 'FAIL'}: {step}: {text}")

    with Mute():
        before = State(stage)
        outcome = start(stage, name)
        first = State(stage)
        total = len(first.sources)
        ok = outcome == "built" and total > 0 and len(first.objects) == total and len(first.stamps) > 0
        check("1 first start", ok, f"{outcome}, {len(first.objects)} objects of {total} sources, stamps {sorted(first.stamps)}")
        if not ok:
            return 1

        outcome = start(stage, name)
        now = State(stage)
        ok = outcome == "no build" and not now.compiled_since(first) and not now.linked_since(first)
        check("2 nothing changed", ok, f"{outcome}, {len(now.compiled_since(first))} objects compiled, linked {now.linked_since(first)}")

        change(exe)
        before = State(stage)
        outcome = start(stage, name)
        now = State(stage)
        ok = outcome == "built" and not now.compiled_since(before) and bool(now.linked_since(before)) and now.stamps != before.stamps
        check("3 changed executable", ok, f"{outcome}, {len(now.compiled_since(before))} of {total} objects compiled, linked {now.linked_since(before)}")

        for step, changed in (("4 changed x86_ops.h, dated 2020", [header]),
                              ("5 changed executable and x86_ops.h, both dated 2020", [exe, header])):
            for path in changed:
                change(path)
            before = State(stage)
            outcome = start(stage, name)
            now = State(stage)
            ok = outcome == "built" and len(now.compiled_since(before)) == total and bool(now.linked_since(before))
            check(step, ok, f"{outcome}, {len(now.compiled_since(before))} of {total} objects compiled, linked {now.linked_since(before)}")

        os.utime(exe)
        before = State(stage)
        outcome = start(stage, name)
        now = State(stage)
        ok = outcome == "no build" and not now.compiled_since(before) and not now.linked_since(before)
        check("6 executable with a new file time", ok, f"{outcome}, {len(now.compiled_since(before))} objects compiled, linked {now.linked_since(before)}")

        shutil.rmtree(stage / "compiler")
        before = State(stage)
        outcome = start(stage, name)
        now = State(stage)
        ok = outcome == "no build" and now.dlls == before.dlls and now.stamps == before.stamps
        check("7 compiler folder deleted", ok, f"{outcome}, linked {now.linked_since(before)}")

    say(f"{'all steps passed' if not failures else f'{failures} steps failed'}; the staged game is in {stage}")
    return 1 if failures else 0


sys.exit(main())
