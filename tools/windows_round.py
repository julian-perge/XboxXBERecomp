#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""One measurement round of XboxXBERecomp#40 on Windows, with the time of each step.

  uv run tools/windows_round.py --bustinout DIR --urbz DIR [--out DIR] [--full-clean]
                                [--urbz-city] [--retries N] [--only STEP ...]

DIR is a checkout of julian-perge/bustinout-recomp or julian-perge/urbz-recomp with assets/ and
the sdk submodule. The round takes ~/tmp/timing.lock once and runs, in order:

1. a clean build of both games at the same time: ninja -t clean in out/build/release keeps the
   configure step and the downloaded dependencies (--full-clean deletes out/build/release, as a
   release check needs), then build.bat. Both builds share the cores of the PC
2. Bustin' Out: build, household, launcher. household starts the game in vulkan and in d3d12 and
   checks the display rows there
3. The Urbz: build, display, launcher. Its ab runs walk to the rooftop in vulkan and d3d12 and print
   the PASS lines of city, so city runs only with --urbz-city
4. the 8 measurements of XboxXBERecomp#40: each game in vulkan and d3d12, with and without frame
   cap and vsync, with --still --draws N --seconds 15 --windows 2 (N is 2078 in Bustin' Out and
   743 in The Urbz). The Urbz pauses its rooftop, so one start measures with the cap and then
   without it (--then-uncapped). The first message of the Bustin' Out household closes during a
   second pass, so Bustin' Out starts the game again for the uncapped measurement

A failed step runs again, up to --retries more times (default 1). A failed build stops the round,
and the Bustin' Out ab runs do not start when its household step, which makes their save, failed.
--only STEP runs only the steps whose name starts with STEP. The output of each attempt stays in
the out folder, beside the evidence of the checks. round.md there holds the time of each
step, also when the round stops early, and the medians of the ab runs beside the round at f6f205a.
The exit code is 0 when each step passed.
"""

import argparse
import contextlib
import json
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import NamedTuple

LOCK = Path.home() / "tmp" / "timing.lock"
GAME_PROCESSES = ("Urbz.exe", "SimsBustinOut.exe")
RENDERERS = ("vulkan", "d3d12")
CAPPINGS = ("capped", "uncapped")
MS_TOLERANCE = 0.15
CHECK_SCRIPT = "tools/check_windows.sh"
MODE_CASE = re.compile(r'^case "\$MODE" in\n(.*?)^esac$', re.MULTILINE | re.DOTALL)
MODE_LABEL = re.compile(r"^ {4}([a-z][a-z0-9_|]*)\)", re.MULTILINE)


class GameInfo(NamedTuple):
    name: str
    scene: str
    draws: int
    evidence: str
    paused_scene: bool


GAMES = {
    "bustinout": GameInfo("Bustin' Out", "household", 2078, "SIMSBO_EVIDENCE_DIR", False),
    "urbz": GameInfo("The Urbz", "city", 743, "URBZ_EVIDENCE_DIR", True),
}
REFERENCE_AT_F6F205A = {
    ("bustinout", "vulkan"): {"state": (1.58, 0.86), "draw": (4.33, 3.30), "fps": (197, 258)},
    ("bustinout", "d3d12"): {"state": (1.54, 0.84), "draw": (3.24, 3.12), "fps": (198, 264)},
    ("urbz", "vulkan"): {"state": (0.62, 0.40), "draw": (1.86, 1.54), "fps": (396, 500)},
    ("urbz", "d3d12"): {"state": (0.60, 0.39), "draw": (1.57, 1.53), "fps": (390, 490)},
}


@dataclass
class Step:
    key: str
    game: str
    command: list[str]
    labels: tuple[str, ...] = ()
    seconds: float = 0.0
    waited: float = 0.0
    skipped: str = ""
    attempts: list[tuple[int, str]] = field(default_factory=list)

    @property
    def passed(self) -> bool:
        return bool(self.attempts) and self.attempts[-1][0] == 0


@dataclass
class AbNumbers:
    draws: float
    state: tuple[float, float]
    draw: tuple[float, float]
    fps: tuple[float, float]
    scaled: bool
    draw_lines_changed: int
    passed: bool | None


def say(text: str) -> None:
    print(text, flush=True)


def bash() -> str:
    for candidate in (os.environ.get("CLAUDE_CODE_GIT_BASH_PATH"), r"C:\msys64\usr\bin\bash.exe"):
        if candidate and Path(candidate).exists():
            return candidate
    raise SystemExit("no MSYS2 bash: set CLAUDE_CODE_GIT_BASH_PATH to its bash.exe")


def last_line(text: str) -> str:
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    return lines[-1] if lines else ""


def pid_runs(pid: int) -> bool:
    out = subprocess.run(
        ["tasklist", "/FI", f"PID eq {pid}", "/FO", "CSV", "/NH"],
        capture_output=True,
        text=True,
        check=False,
    )
    return out.returncode != 0 or f'"{pid}"' in out.stdout


def take_lock() -> float:
    start = time.time()
    told = ""
    while True:
        try:
            fd = os.open(LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            holder = LOCK.read_text(errors="replace").strip() if LOCK.exists() else ""
            found = re.match(r"windows_round\.py, pid (\d+),", holder)
            pid = int(found.group(1)) if found else 0
            if pid and not pid_runs(pid):
                with contextlib.suppress(OSError):
                    if LOCK.read_text(errors="replace").strip() == holder:
                        say(f"removing the lock of pid {pid}, which no longer runs: {holder}")
                        LOCK.unlink()
                continue
            if holder != told:
                say(f"waiting for {LOCK}: {holder}")
                told = holder
            time.sleep(10)
            continue
        with os.fdopen(fd, "w") as f:
            f.write(f"windows_round.py, pid {os.getpid()}, {time.strftime('%Y-%m-%d %H:%M:%S')}\n")
        return time.time() - start


def games_running() -> bool:
    out = subprocess.run(
        ["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True, check=False
    )
    return any(f'"{p}"' in line for line in out.stdout.splitlines() for p in GAME_PROCESSES)


def wait_quiet() -> float:
    start = time.time()
    while games_running():
        time.sleep(5)
    return time.time() - start


def run_logged(command: list[str], cwd: Path, out: Path, env: dict[str, str]) -> tuple[int, str]:
    with out.open("w", encoding="utf-8", errors="replace") as f:
        proc = subprocess.run(
            command, cwd=cwd, env=env, stdout=f, stderr=subprocess.STDOUT, check=False
        )
    return proc.returncode, out.read_text(encoding="utf-8", errors="replace")


def ninja_of(build: Path) -> str | None:
    cache = build / "CMakeCache.txt"
    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith("CMAKE_MAKE_PROGRAM:"):
            return line.split("=", 1)[1]
    return None


class BuildResult(NamedTuple):
    code: int
    detail: str
    cleaned: bool


def clean(build: Path, full: bool) -> str:
    if full:
        subprocess.run(
            ["cmd", "/c", "rmdir", "/s", "/q", str(build)], check=False, capture_output=True
        )
        if build.exists():
            return f"{build} is still there after rmdir: a program holds a file in it"
        return ""
    if not (build / "CMakeCache.txt").exists():
        return ""
    ninja = ninja_of(build)
    if ninja is None:
        return f"no CMAKE_MAKE_PROGRAM in {build / 'CMakeCache.txt'}"
    done = subprocess.run(
        [ninja, "-C", str(build), "-t", "clean"], check=False, capture_output=True
    )
    if done.returncode:
        return f"ninja -t clean failed: {done.stdout.decode(errors='replace')[-300:]}"
    return ""


def clean_build(repo: Path, out: Path, full: bool, cleaning: bool) -> BuildResult:
    build = repo / "out" / "build" / "release"
    start = time.time()
    if cleaning and (why := clean(build, full)):
        return BuildResult(1, why, cleaned=False)
    cleaned = time.time() - start
    start = time.time()
    code, text = run_logged(
        ["cmd", "/c", str(repo / "build.bat")], repo, out, {**os.environ, "CI": "1"}
    )
    return BuildResult(
        code,
        (
            f"clean {cleaned:.0f} s, build.bat {time.time() - start:.0f} s, exit {code}: "
            f"{last_line(text)}"
        ),
        cleaned=True,
    )


def safe_clean_build(repo: Path, out: Path, full: bool, cleaning: bool) -> BuildResult:
    try:
        return clean_build(repo, out, full, cleaning)
    except (OSError, subprocess.SubprocessError) as error:
        return BuildResult(1, f"{type(error).__name__}: {error}", cleaned=not cleaning)


def ab_numbers(path: Path) -> AbNumbers | None:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        median = data.get("median_at_reference_draws") or data["median"]
        return AbNumbers(
            draws=data["draws"][0],
            state=(median["old"]["state"], median["new"]["state"]),
            draw=(median["old"]["draw"], median["new"]["draw"]),
            fps=(data["median"]["old"]["fps"], data["median"]["new"]["fps"]),
            scaled="median_at_reference_draws" in data,
            draw_lines_changed=max(data["frames"]["draw_lines_changed"]),
            passed=data.get("passed"),
        )
    except OSError, ValueError, KeyError, TypeError:
        return None


def numbers_table(out: Path, steps: list[Step]) -> tuple[list[str], bool]:
    lines = [
        (
            "| game, renderer | capped run | SendState ms, old -> new | at f6f205a"
            " | draw ms, old -> new | at f6f205a | fps uncapped, old -> new | at f6f205a"
            " | draw lines changed, capped and uncapped |"
        ),
        "|---|---|---|---|---|---|---|---|---|",
    ]
    within = True
    for game, info in GAMES.items():
        for renderer in RENDERERS:
            ref = REFERENCE_AT_F6F205A[(game, renderer)]
            runs = {}
            for capping in CAPPINGS:
                label = f"round-{renderer}-{capping}"
                numbers = ab_numbers(out / game / f"ab-{label}.json")
                ok = any(s.passed for s in steps if s.game == game and label in s.labels)
                if numbers is not None and numbers.passed is not None:
                    ok = numbers.passed
                runs[capping] = (ok, numbers)
            ok, capped = runs["capped"]
            if capped is None or not ok:
                lines.append(
                    f"| {info.name}, {renderer} | {'FAIL' if capped else 'no result'}"
                    " | | | | | | | |"
                )
                within = False
                continue
            for got, want in ((capped.state, ref["state"]), (capped.draw, ref["draw"])):
                if any(abs(g - w) > MS_TOLERANCE for g, w in zip(got, want, strict=True)):
                    within = False
            u_ok, uncapped = runs["uncapped"]
            if uncapped is None:
                fps, changed = "no result", "-"
            else:
                fps = f"{uncapped.fps[0]:.0f} -> {uncapped.fps[1]:.0f}" + ("" if u_ok else " FAIL")
                changed = str(uncapped.draw_lines_changed)
            scaled = (
                f", scaled to {info.draws}" if capped.scaled and capped.draws != info.draws else ""
            )
            lines.append(
                f"| {info.name}, {renderer} | {capped.draws:.0f} draws{scaled}"
                f" | {capped.state[0]:.2f} -> {capped.state[1]:.2f}"
                f" | {ref['state'][0]:.2f} -> {ref['state'][1]:.2f}"
                f" | {capped.draw[0]:.2f} -> {capped.draw[1]:.2f}"
                f" | {ref['draw'][0]:.2f} -> {ref['draw'][1]:.2f}"
                f" | {fps} | {ref['fps'][0]} -> {ref['fps'][1]}"
                f" | {capped.draw_lines_changed}, {changed} |"
            )
    return lines, within


def write_summary(
    out: Path, steps: list[Step], start: float, lock_wait: float, args: argparse.Namespace
) -> None:
    total = time.time() - start
    lines = [
        "# Windows round",
        "",
        (
            f"Started {time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(start))}, "
            f"{'full clean' if args.full_clean else 'ninja -t clean'} builds of both games at the"
            f" same time. Bustin' Out at {args.bustinout.resolve()}, The Urbz at"
            f" {args.urbz.resolve()}. Waited {lock_wait:.0f} s for {LOCK} before the start."
        ),
        "",
        "| # | step | seconds | waited for another game, s | attempts | result |",
        "|---|---|---|---|---|---|",
    ]
    for n, step in enumerate(steps, 1):
        if step.skipped:
            result = f"not run: {step.skipped}"
        elif step.attempts:
            result = f"{'PASS' if step.passed else 'FAIL'}: {step.attempts[-1][1]}"
        else:
            result = "not run"
        lines.append(
            f"| {n} | {step.key} | {step.seconds:.0f} | {step.waited:.0f} | {len(step.attempts)}"
            f" | {result.replace('|', '/')} |"
        )
    lines += ["", f"Total: {total:.0f} s ({total / 60:.1f} min) from the start of the first step."]
    table, within = numbers_table(out, steps)
    lines += [
        "",
        "## Numbers",
        "",
        (
            "Medians per frame. SendState is the state column of ab. The ms of a capped run are"
            " scaled to the reference draw count of the game (743 or 2078), which changes a"
            " number only when the run drew another frame."
        ),
        "",
        *table,
        "",
        (
            f"SendState and draw of every capped run within {MS_TOLERANCE} ms of f6f205a: "
            f"{'yes' if within else 'no'}."
        ),
    ]
    (out / "round.md").write_text("\n".join(lines) + "\n")
    say("\n".join(lines))


def plan(args: argparse.Namespace) -> list[Step]:
    steps = [Step("build", "both", [])]
    for game, info in GAMES.items():
        if game == "bustinout":
            modes = ["build", info.scene, "launcher"]
        else:
            city = [f"{info.scene} {r}" for r in RENDERERS] if args.urbz_city else []
            modes = ["build", *city, "display", "launcher"]
        steps += [Step(f"{game} {m}", game, [CHECK_SCRIPT, *m.split()]) for m in modes]
    for game, info in GAMES.items():
        for renderer in RENDERERS:
            ab = [CHECK_SCRIPT, "ab", renderer]
            options = ["--still", "--draws", str(info.draws), "--seconds", "15", "--windows", "2"]
            capped, uncapped = (f"round-{renderer}-{capping}" for capping in CAPPINGS)
            if info.paused_scene:
                command = [*ab, capped, *options, "--then-uncapped", uncapped]
                steps.append(Step(f"{game} ab {renderer}", game, command, (capped, uncapped)))
                continue
            for label, extra in ((capped, []), (uncapped, ["--uncapped"])):
                command = [*ab, label, *options, *extra]
                key = f"{game} ab {renderer} {label.rsplit('-', 1)[1]}"
                steps.append(Step(key, game, command, (label,)))
    if args.only:
        steps = [s for s in steps if any(s.key.startswith(o) for o in args.only)]
    return steps


def modes_of(script: str) -> set[str]:
    block = MODE_CASE.search(script)
    labels = MODE_LABEL.findall(block[1]) if block else []
    return {mode for label in labels for mode in label.split("|")}


def problems(steps: list[Step], scripts: dict[str, str], only: list[str] | None) -> list[str]:
    found = []
    for game, script in scripts.items():
        modes = modes_of(script)
        called = {s.command[1] for s in steps if s.game == game}
        found += [
            f"{CHECK_SCRIPT} of {GAMES[game].name} has no mode {mode}, it has"
            f" {', '.join(sorted(modes)) or 'none that can be read'}: change plan() in"
            " tools/windows_round.py"
            for mode in sorted(called - modes)
        ]
    found += [
        f'--only "{o}" matches no step'
        for o in only or []
        if not any(s.key.startswith(o) for s in steps)
    ]
    return found


def run_build(
    step: Step, slug: str, repos: dict[str, Path], out: Path, args: argparse.Namespace
) -> None:
    todo = list(GAMES)
    unclean = set(GAMES)
    results: dict[str, BuildResult] = {}
    for attempt in range(1 + args.retries):
        with ThreadPoolExecutor(len(todo)) as pool:
            jobs = {
                g: pool.submit(
                    safe_clean_build,
                    repos[g],
                    out / f"{slug}-{g}-try{attempt + 1}.txt",
                    args.full_clean,
                    g in unclean,
                )
                for g in todo
            }
            results.update({g: j.result() for g, j in jobs.items()})
        unclean = {g for g in unclean if not results[g].cleaned}
        code = max(results[g].code for g in GAMES)
        detail = "; ".join(f"{GAMES[g].name}: {results[g].detail}" for g in GAMES)
        step.attempts.append((code, detail))
        say(f"build: attempt {attempt + 1}, {detail}")
        todo = [g for g in GAMES if results[g].code]
        if not todo:
            return


def run_check(
    step: Step, slug: str, repos: dict[str, Path], out: Path, args: argparse.Namespace
) -> None:
    shell = bash()
    env = {
        **os.environ,
        GAMES[step.game].evidence: str(out / step.game),
        "PATH": str(Path(shell).parent) + os.pathsep + os.environ.get("PATH", ""),
    }
    for attempt in range(1 + args.retries):
        if step.labels:
            step.waited += wait_quiet()
            for label in step.labels:
                (out / step.game / f"ab-{label}.json").unlink(missing_ok=True)
        start = time.time()
        target = out / f"{slug}-try{attempt + 1}.txt"
        code, text = run_logged([shell, *step.command], repos[step.game], target, env)
        detail = f"{time.time() - start:.0f} s: {last_line(text)}"
        step.attempts.append((code, detail))
        say(f"{step.key}: attempt {attempt + 1}, exit {code}, {detail}")
        if code == 0:
            return


def main() -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--bustinout", required=True, type=Path)
    ap.add_argument("--urbz", required=True, type=Path)
    ap.add_argument(
        "--out", type=Path, default=Path("out") / "round" / time.strftime("%Y%m%d-%H%M%S")
    )
    ap.add_argument("--full-clean", action="store_true")
    ap.add_argument("--urbz-city", action="store_true")
    ap.add_argument("--retries", type=int, default=1)
    ap.add_argument(
        "--only", action="append", help="run only the steps whose name starts with this"
    )
    args = ap.parse_args()
    if sys.platform != "win32":
        sys.exit("windows_round.py runs on Windows only")
    bash()
    repos = {"bustinout": args.bustinout.resolve(), "urbz": args.urbz.resolve()}
    out = args.out.resolve()
    for game in GAMES:
        (out / game).mkdir(parents=True, exist_ok=True)
    steps = plan(args)
    scripts = {g: (repos[g] / CHECK_SCRIPT).read_text(encoding="utf-8") for g in GAMES}
    if found := problems(steps, scripts, args.only):
        sys.exit("\n".join(found))
    LOCK.parent.mkdir(parents=True, exist_ok=True)
    lock_wait = take_lock()
    start = time.time()
    try:
        for n, step in enumerate(steps, 1):
            slug = f"{n:02d}-{step.key.replace(' ', '-')}"
            failed = {s.key for s in steps if s.attempts and not s.passed}
            if "build" in failed:
                step.skipped = "the build failed"
                continue
            if step.labels and step.game == "bustinout" and "bustinout household" in failed:
                step.skipped = "household, which makes the save of ab, failed"
                continue
            step_start = time.time()
            if step.key == "build":
                run_build(step, slug, repos, out, args)
            else:
                run_check(step, slug, repos, out, args)
            step.seconds = time.time() - step_start - step.waited
    finally:
        with contextlib.suppress(OSError):
            if f"pid {os.getpid()}," in LOCK.read_text(errors="replace"):
                LOCK.unlink()
        write_summary(out, steps, start, lock_wait, args)
    ok = all(s.passed for s in steps)
    say(
        f"{'PASS' if ok else 'FAIL'}: round in {(time.time() - start) / 60:.1f} min, "
        f"wrote {out / 'round.md'}"
    )
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
