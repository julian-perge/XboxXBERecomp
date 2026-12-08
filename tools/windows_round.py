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
   release check needs), then build.bat
2. Bustin' Out: build, household vulkan, household d3d12, display, launcher
3. The Urbz: build, display, launcher. Its ab runs walk to the rooftop in vulkan and d3d12 and print
   the PASS lines of city, so city runs only with --urbz-city
4. the 8 ab runs: each game, vulkan and d3d12, with and without frame cap and vsync, with
   --still --draws N --seconds 15 --windows 2 (N is 2078 in Bustin' Out and 743 in The Urbz)

A failed step runs again, up to --retries more times (default 1). The output of each attempt stays
in the out folder, beside the evidence of the checks. round.md there holds the time of each step
and the medians of the ab runs beside the round at f6f205a. The exit code is 0 when each step
passed.
"""

import argparse
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import NamedTuple

LOCK = Path.home() / "tmp" / "timing.lock"
GAME_PROCESSES = ("Urbz.exe", "SimsBustinOut.exe")


class GameInfo(NamedTuple):
    name: str
    scene: str
    draws: int
    evidence: str


GAMES = {
    "bustinout": GameInfo("Bustin' Out", "household", 2078, "SIMSBO_EVIDENCE_DIR"),
    "urbz": GameInfo("The Urbz", "city", 743, "URBZ_EVIDENCE_DIR"),
}
RENDERERS = ("vulkan", "d3d12")
REFERENCE_AT_F6F205A = {
    ("bustinout", "vulkan"): {"state": (1.58, 0.86), "draw": (4.33, 3.30), "fps": (197, 258)},
    ("bustinout", "d3d12"): {"state": (1.54, 0.84), "draw": (3.24, 3.12), "fps": (198, 264)},
    ("urbz", "vulkan"): {"state": (0.62, 0.40), "draw": (1.86, 1.54), "fps": (396, 500)},
    ("urbz", "d3d12"): {"state": (0.60, 0.39), "draw": (1.57, 1.53), "fps": (390, 490)},
}
MS_TOLERANCE = 0.15


@dataclass
class Step:
    key: str
    game: str
    command: list[str]
    seconds: float = 0.0
    attempts: list[tuple[float, int, str]] = field(default_factory=list)

    @property
    def passed(self) -> bool:
        return bool(self.attempts) and self.attempts[-1][1] == 0


def say(text: str) -> None:
    print(text, flush=True)


def bash() -> str:
    for candidate in (os.environ.get("CLAUDE_CODE_GIT_BASH_PATH"), r"C:\msys64\usr\bin\bash.exe"):
        if candidate and Path(candidate).exists():
            return candidate
    return "bash"


def last_line(text: str) -> str:
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    return lines[-1] if lines else ""


def games_running() -> list[str]:
    out = subprocess.run(
        ["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True, check=False
    )
    return [
        line for line in out.stdout.splitlines() if any(f'"{p}"' in line for p in GAME_PROCESSES)
    ]


def wait_quiet(log: list[str]) -> None:
    start = time.time()
    while games_running():
        time.sleep(5)
    if time.time() - start > 1:
        log.append(f"waited {time.time() - start:.0f} s for another game on this PC to end")


def run_logged(command: list[str], cwd: Path, out: Path, env: dict[str, str]) -> tuple[int, str]:
    with out.open("w", encoding="utf-8", errors="replace") as f:
        proc = subprocess.run(
            command, cwd=cwd, env=env, stdout=f, stderr=subprocess.STDOUT, check=False
        )
    text = out.read_text(encoding="utf-8", errors="replace")
    return proc.returncode, text


def ninja_of(build: Path) -> str:
    for line in (build / "CMakeCache.txt").read_text(errors="replace").splitlines():
        if line.startswith("CMAKE_MAKE_PROGRAM:"):
            return line.split("=", 1)[1]
    raise SystemExit(f"no CMAKE_MAKE_PROGRAM in {build / 'CMakeCache.txt'}")


def clean_build(repo: Path, out: Path, full: bool) -> tuple[int, str, dict[str, float]]:
    build = repo / "out" / "build" / "release"
    times: dict[str, float] = {}
    start = time.time()
    if full:
        subprocess.run(
            ["cmd", "/c", "rmdir", "/s", "/q", str(build)], check=False, capture_output=True
        )
    elif (build / "CMakeCache.txt").exists():
        subprocess.run(
            [ninja_of(build), "-C", str(build), "-t", "clean"], check=True, capture_output=True
        )
    times["clean"] = time.time() - start
    start = time.time()
    env = {**os.environ, "CI": "1"}
    code, text = run_logged(["cmd", "/c", str(repo / "build.bat")], repo, out, env)
    times["build.bat"] = time.time() - start
    return code, text, times


@dataclass
class AbNumbers:
    draws: float
    state: tuple[float, float]
    draw: tuple[float, float]
    fps: tuple[float, float]
    scaled: bool
    draw_lines_changed: int


def ab_numbers(evidence: Path, label: str) -> AbNumbers | None:
    path = evidence / f"ab-{label}.json"
    if not path.exists():
        return None
    data = json.loads(path.read_text())
    median = data.get("median_at_reference_draws") or data["median"]

    def pair(source: dict[str, dict[str, float]], name: str) -> tuple[float, float]:
        return source["old"][name], source["new"][name]

    return AbNumbers(
        draws=data["draws"][0],
        state=pair(median, "state"),
        draw=pair(median, "draw"),
        fps=pair(data["median"], "fps"),
        scaled="median_at_reference_draws" in data,
        draw_lines_changed=max(data["frames"]["draw_lines_changed"]),
    )


def numbers_table(out: Path) -> tuple[list[str], bool]:
    lines = [
        (
            "| game, renderer | measured at | SendState ms, old -> new | at f6f205a"
            " | draw ms, old -> new | at f6f205a | fps uncapped, old -> new | at f6f205a"
            " | draw lines changed |"
        ),
        "|---|---|---|---|---|---|---|---|---|",
    ]
    within = True
    for game, info in GAMES.items():
        for renderer in RENDERERS:
            ref = REFERENCE_AT_F6F205A[(game, renderer)]
            capped = ab_numbers(out / game, f"round-{renderer}-capped")
            uncapped = ab_numbers(out / game, f"round-{renderer}-uncapped")
            if capped is None:
                lines.append(f"| {info.name}, {renderer} | no capped run | | | | | | | |")
                within = False
                continue
            state, draw = capped.state, capped.draw
            for got, want in ((state, ref["state"]), (draw, ref["draw"])):
                if any(abs(g - w) > MS_TOLERANCE for g, w in zip(got, want, strict=True)):
                    within = False
            fps = f"{uncapped.fps[0]:.0f} -> {uncapped.fps[1]:.0f}" if uncapped else "no run"
            changed = [capped.draw_lines_changed, uncapped.draw_lines_changed if uncapped else "-"]
            lines.append(
                f"| {info.name}, {renderer} | {capped.draws:.0f} draws"
                f"{f' (scaled to {info.draws})' if capped.scaled else ''}"
                f" | {state[0]:.2f} -> {state[1]:.2f}"
                f" | {ref['state'][0]:.2f} -> {ref['state'][1]:.2f}"
                f" | {draw[0]:.2f} -> {draw[1]:.2f} | {ref['draw'][0]:.2f} -> {ref['draw'][1]:.2f}"
                f" | {fps} | {ref['fps'][0]} -> {ref['fps'][1]} | {changed[0]}, {changed[1]} |"
            )
    return lines, within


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
    ap.add_argument("--only", action="append", help="run only the steps whose key starts with this")
    args = ap.parse_args()
    if sys.platform != "win32":
        sys.exit("windows_round.py runs on Windows only")
    repos = {"bustinout": args.bustinout.resolve(), "urbz": args.urbz.resolve()}
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    notes: list[str] = []
    steps: list[Step] = [Step("build", "both", [])]
    for game, info in GAMES.items():
        modes = ["build"]
        if game == "bustinout" or args.urbz_city:
            modes += [f"{info.scene} {r}" for r in RENDERERS]
        modes += ["display", "launcher"]
        steps += [Step(f"{game} {m}", game, ["tools/check_windows.sh", *m.split()]) for m in modes]
    for game, info in GAMES.items():
        for capping in ("capped", "uncapped"):
            for renderer in RENDERERS:
                command = [
                    "tools/check_windows.sh",
                    "ab",
                    renderer,
                    f"round-{renderer}-{capping}",
                    "--still",
                ]
                command += ["--draws", str(info.draws), "--seconds", "15", "--windows", "2"]
                command += ["--uncapped"] if capping == "uncapped" else []
                steps.append(Step(f"{game} ab {renderer} {capping}", game, command))
    if args.only:
        steps = [s for s in steps if any(s.key.startswith(o) for o in args.only)]

    waited = time.time()
    while LOCK.exists():
        time.sleep(10)
    if time.time() - waited > 1:
        notes.append(f"waited {time.time() - waited:.0f} s for {LOCK}")
    LOCK.parent.mkdir(parents=True, exist_ok=True)
    LOCK.write_text(f"windows_round.py, pid {os.getpid()}, {time.strftime('%Y-%m-%d %H:%M:%S')}\n")
    round_start = time.time()
    try:
        for n, step in enumerate(steps, 1):
            slug = f"{n:02d}-{step.key.replace(' ', '-')}"
            step_start = time.time()
            for attempt in range(1 + args.retries):
                if step.key == "build":
                    with ThreadPoolExecutor(2) as pool:
                        jobs = {
                            g: pool.submit(
                                clean_build, repos[g], out / f"{slug}-{g}.txt", args.full_clean
                            )
                            for g in GAMES
                        }
                        results = {g: j.result() for g, j in jobs.items()}
                    code = max(r[0] for r in results.values())
                    detail = "; ".join(
                        f"{GAMES[g].name}: clean {r[2]['clean']:.0f} s,"
                        f" build.bat {r[2]['build.bat']:.0f} s, exit {r[0]}"
                        for g, r in results.items()
                    )
                else:
                    if " ab " in step.key:
                        wait_quiet(notes)
                    env = {**os.environ, GAMES[step.game].evidence: str(out / step.game)}
                    a_start = time.time()
                    target = out / f"{slug}-try{attempt + 1}.txt"
                    code, text = run_logged([bash(), *step.command], repos[step.game], target, env)
                    detail = f"{time.time() - a_start:.0f} s: {last_line(text)}"
                step.attempts.append((time.time() - step_start, code, detail))
                say(f"{step.key}: attempt {attempt + 1}, exit {code}, {detail}")
                if code == 0:
                    break
            step.seconds = time.time() - step_start
    finally:
        LOCK.unlink(missing_ok=True)
    total = time.time() - round_start
    lines = [
        "# Windows round",
        "",
        (
            f"Started {time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(round_start))}, "
            f"{'full clean' if args.full_clean else 'ninja -t clean'} builds. "
            f"Bustin' Out at {repos['bustinout']}, The Urbz at {repos['urbz']}."
        ),
        "",
        "| # | step | seconds | attempts | result |",
        "|---|---|---|---|---|",
    ]
    for n, step in enumerate(steps, 1):
        result = step.attempts[-1][2] if step.attempts else "not run"
        lines.append(
            f"| {n} | {step.key} | {step.seconds:.0f} | {len(step.attempts)} | "
            f"{'PASS' if step.passed else 'FAIL'}: {result.replace('|', '/')} |"
        )
    lines += ["", f"Total: {total:.0f} s ({total / 60:.1f} min).", ""]
    lines += [f"- {note}" for note in notes]
    table, within = numbers_table(out)
    lines += [
        "",
        "## Numbers",
        "",
        (
            "Medians per frame. SendState is the state column of ab. A capped run on another"
            " frame than the reference is scaled to the reference draw count."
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
    ok = all(s.passed for s in steps)
    say(f"{'PASS' if ok else 'FAIL'}: round in {total / 60:.1f} min, wrote {out / 'round.md'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
