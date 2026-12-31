#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Fails when the source breaks a rule of AGENTS.md that a search can find.

  uv run tests/rules/run.py [--root DIR] [--base COMMIT]

--root checks another checkout. --base is the commit that the branch started from, by default the
merge base with origin/main. The rules about fixes and about new scripts read the commits after it.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

REPO = Path(__file__).resolve().parent.parent.parent
SOURCE_SUFFIXES = {".cpp", ".h"}
SCRIPT_SUFFIXES = {".py", ".sh", ".bat", ".ps1"}
FIX = re.compile(
    r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\b.{0,100}?(?:#|/issues/)\d+", re.IGNORECASE
)
UNTESTED = re.compile(r"^Untested: \S.{19,}", re.MULTILINE)
ATOMIC = re.compile(r"\bstd::atomic(?:\s*<[^;{}]+?>|_\w+)?(?:\s*[*&]\s*|\s+)(\w+)")
WAIT = re.compile(
    r"\bstd::(?:latch|barrier|counting_semaphore|binary_semaphore)\b"
    r"|\bstd::atomic_(?:flag_)?(?:wait(?:_explicit)?|notify_one|notify_all)\s*\("
    r"|(?P<object>\b\w+)\s*(?:\.|->)\s*(?:wait|notify_one|notify_all)\s*\("
)


class Ban(NamedTuple):
    pattern: re.Pattern
    owner: str
    use: str


BANS = [
    Ban(
        re.compile(
            r"\b(?:MessageBox(?:Ex|Indirect)?[AW]?|TaskDialog\w*|SDL_Show(?:Simple)?MessageBox)\s*\("
        ),
        "runtime/app/message.cpp",
        "call app::ShowError or app::Ask of app/message.h, because a box of its own hangs an"
        " unattended start",
    ),
    Ban(
        re.compile(r"\bstd::_Exit\s*\("),
        "runtime/core/log.cpp",
        "call logx::Exit of core/log.h, because std::_Exit loses the log lines that still wait for"
        " the writer thread",
    ),
]


def git(root: Path, *args: str) -> str:
    done = subprocess.run(["git", "-C", root, *args], capture_output=True, text=True, check=False)
    if done.returncode:
        sys.exit(f"git {' '.join(args)}: {done.stderr.strip()}")
    return done.stdout


def banned_calls(root: Path) -> list[str]:
    found = []
    atomics = set()
    waits = []
    for path in sorted((root / "runtime").rglob("*")):
        name = path.relative_to(root).as_posix()
        if path.suffix not in SOURCE_SUFFIXES:
            continue
        source = path.read_text(encoding="utf-8")
        atomics.update(ATOMIC.findall(source))
        for match in WAIT.finditer(source):
            number = source.count("\n", 0, match.start()) + 1
            waits.append((name, number, match))
        for number, line in enumerate(source.splitlines(), 1):
            found += [
                f"{name}:{number}: {match.group().rstrip('( ')} belongs in {ban.owner}: {ban.use}"
                for ban in BANS
                if name != ban.owner and (match := ban.pattern.search(line))
            ]
    for name, number, match in waits:
        if match["object"] is None or match["object"] in atomics:
            found.append(
                f"{name}:{number}: {match.group().rstrip('( ')}: use std::mutex and"
                " std::condition_variable to avoid importing MSVCP140_ATOMIC_WAIT.dll on Windows"
            )
    return found


def fixes_without_a_test(root: Path, base: str) -> list[str]:
    for line in git(
        root, "diff", "--numstat", f"{base}...HEAD", "--", "tests", ":!*.md"
    ).splitlines():
        added, deleted, name = line.split("\t")
        fixed_mismatch = name.endswith("/known_mismatches.toml") and deleted != "0"
        if added not in ("0", "-") or fixed_mismatch:
            return []
    found = []
    for commit in git(root, "rev-list", "--no-merges", f"{base}..HEAD").split():
        message = git(root, "show", "--no-patch", "--format=%B", commit)
        files = git(root, "show", "--name-only", "--format=", commit).split()
        fixes_code = FIX.search(message) and any(
            name.startswith(("runtime/", "tools/")) for name in files
        )
        if fixes_code and not UNTESTED.search(message):
            found.append(
                f"{commit[:7]} {message.splitlines()[0]!r} fixes an issue and the branch adds"
                " nothing to tests/: put the program that proved the fix there, or say in a line"
                " 'Untested: ...' of the commit message why no test can hold it and where the proof"
                " is"
            )
    return found


def new_scripts(root: Path, base: str) -> list[str]:
    options = ["-z", "--no-renames", "--diff-filter=A", "--name-only"]
    folders = ["--", "tools", "tests"]
    added = {
        commit[:7]: git(root, "show", "--format=", *options, commit, *folders)
        for commit in git(root, "rev-list", "--no-merges", f"{base}..HEAD").split()
    }
    # A merge commit can add a file that none of its parents has.
    added["the branch"] = git(root, "diff", *options, f"{base}...HEAD", *folders)
    found = {}
    for adds, names in added.items():
        for name in names.split("\0"):
            if Path(name).suffix in SCRIPT_SUFFIXES:
                found.setdefault(name, adds)
    return [
        f"{adds} adds {name}: write a new tool or test in Blood, in tools/blood"
        for name, adds in found.items()
    ]


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--root", type=Path, default=REPO)
    parser.add_argument("--base")
    args = parser.parse_args()
    base = args.base or git(args.root, "merge-base", "origin/main", "HEAD").strip()
    found = banned_calls(args.root) + fixes_without_a_test(args.root, base)
    found += new_scripts(args.root, base)
    print("\n".join([*found, f"FAIL: {len(found)} broken rules" if found else "PASS"]))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
