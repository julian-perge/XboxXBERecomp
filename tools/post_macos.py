#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Builds both games with this commit on a Mac, runs the checks and posts recomp-build/macos.

  uv run tools/post_macos.py [--games DIR] [--no-status]

The games build from the real XBE, so this needs DIR/bustinout-recomp/assets and
DIR/urbz-recomp/assets with the files of the games. DIR is by default the folder that holds the
primary checkout of this repository. Each game is cloned at its default branch into out/games of
this checkout, where a second run is incremental.

The commit must be on GitHub and the checkout must have no changes. --no-status builds and tests
without both rules and posts nothing.
"""

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OWNER = "julian-perge"
REPO_NAME = "XboxXBERecomp"
GAMES = ("bustinout-recomp", "urbz-recomp")
CONTEXT = "recomp-build/macos"
NOT_RUN = 4
GAME_STEPS = {
    "tools-test": ["blood", "--frozen", "test"],
    "facts": ["blood", "--frozen", "run", "recomp.main", "--", "facts", "--check"],
    "pins": ["blood", "--frozen", "run", "recomp.main", "--", "pins"],
}
# The steps of the job `tests` in .github/workflows/system.yml
STEPS = {
    "blood-fetch": ["blood", "pkg", "fetch"],
    "blood-check": ["blood", "--frozen", "check"],
    "blood-lint": ["blood", "--frozen", "lint"],
    "blood-test": ["blood", "--frozen", "test"],
    "blood-build": ["blood", "--frozen", "build", "recomp.main", "-o", "out/recomp"],
    "rules": ["blood", "--frozen", "run", "recomp.main", "--", "rules"],
    "facts": ["blood", "--frozen", "run", "recomp.main", "--", "facts", "--check"],
    "pins": ["blood", "--frozen", "run", "recomp.main", "--", "pins"],
    "compare": ["blood", "--frozen", "run", "recomp.main", "--", "compare"],
    "tests": ["blood", "--frozen", "run", "recomp.main", "--", "test"],
    "mutations": ["blood", "--frozen", "run", "recomp.main", "--", "mutations"],
}


def git(folder: Path, *args: str | Path) -> str:
    done = subprocess.run(
        ["git", "-C", folder, *args], stdout=subprocess.PIPE, text=True, check=False
    )
    if done.returncode:
        sys.exit(f"git {' '.join(map(str, args))} failed in {folder}")
    return done.stdout.strip()


def is_clean() -> bool:
    return not git(REPO, "status", "--porcelain")


def link(path: Path, target: Path) -> None:
    if path.is_symlink():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)
    path.symlink_to(target, target_is_directory=True)


def check_out_sdk(folder: Path, sha: str) -> None:
    # Blood refuses a package path through a link.
    if (folder / ".git").exists():
        git(folder, "checkout", "--quiet", "--force", "--detach", sha)
        return
    if folder.exists():
        shutil.rmtree(folder)
    git(REPO, "worktree", "prune")
    git(REPO, "worktree", "add", "--quiet", "--detach", folder, sha)


def game_tools_pass(name: str, folder: Path) -> bool:
    copy = ["blood", "--frozen", "run", "recomp.main", "--", "pins", "--copy", str(folder)]
    code = subprocess.run(copy, cwd=REPO, check=False).returncode
    if code == NOT_RUN:
        return True
    return code == 0 and all(
        passes(f"{name}-{what}", command, folder) for what, command in GAME_STEPS.items()
    )


def prepare_template(sha: str) -> Path:
    folder = REPO / "out" / "games" / "template"
    shutil.copytree(REPO / "templates" / "game", folder, dirs_exist_ok=True)
    check_out_sdk(folder / "sdk", sha)
    return folder


def prepare(game: str, assets: Path, sha: str) -> Path:
    folder = REPO / "out" / "games" / game
    if folder.is_symlink():
        sys.exit(f"{folder} is a link, and this script replaces folders in it. Remove the link.")
    if not (folder / ".git").exists():
        folder.parent.mkdir(parents=True, exist_ok=True)
        url = f"https://github.com/{OWNER}/{game}.git"
        git(REPO, "clone", "--quiet", "--depth", "1", url, folder)
    if (folder / "sdk").is_symlink():
        (folder / "sdk").unlink()
    git(folder, "fetch", "--quiet", "--no-recurse-submodules", "--depth", "1", "origin", "HEAD")
    git(folder, "-c", "submodule.recurse=false", "checkout", "--quiet", "--force", "FETCH_HEAD")
    check_out_sdk(folder / "sdk", sha)
    link(folder / "assets", assets)
    expected = json.loads((folder / ".recomp.json").read_text(encoding="utf-8"))["original"]["sha1"]
    if hashlib.sha1((assets / "default.xbe").read_bytes()).hexdigest() != expected:
        sys.exit(f"{assets / 'default.xbe'} is not the XBE that .recomp.json of {game} names.")
    return folder


def passes(what: str, command: list[str], folder: Path) -> bool:
    print(f"== {what}", flush=True)
    log = REPO / "out" / f"{what}.log"
    with log.open("w", encoding="utf-8") as out:
        code = subprocess.run(
            command, cwd=folder, stdout=out, stderr=subprocess.STDOUT, check=False
        ).returncode
    if code:
        print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-30:]))
    print(f"{'FAIL' if code else 'PASS'} {what}, the log is {log}", flush=True)
    return code == 0


def post(sha: str, failed: str | None) -> None:
    description = f"FAIL in {failed}" if failed else "Both games from the real XBE, and the tests"
    fields = {"state": "failure" if failed else "success", "context": CONTEXT}
    fields["description"] = description
    command = ["gh", "api", "--silent", f"repos/{OWNER}/{REPO_NAME}/statuses/{sha}"]
    for name, value in fields.items():
        command += ["-f", f"{name}={value}"]
    if subprocess.run(command, check=False).returncode:
        sys.exit(f"The status of {sha} was not posted. Is the commit on GitHub?")
    print(f"Posted {CONTEXT}={fields['state']} on {sha}")


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    primary = Path(git(REPO, "rev-parse", "--path-format=absolute", "--git-common-dir")).parent
    parser.add_argument("--games", type=Path, default=primary.parent, metavar="DIR")
    parser.add_argument("--no-status", action="store_true")
    args = parser.parse_args()
    if sys.platform != "darwin":
        sys.exit("This runs on a Mac only.")
    if not args.no_status and not is_clean():
        sys.exit("The checkout has changes. Commit and push them, or pass --no-status.")
    sha = git(REPO, "rev-parse", "HEAD")
    failed = None
    for game in GAMES:
        folder = prepare(game, (args.games / game / "assets").resolve(strict=True), sha)
        if not passes(game, ["./build.sh"], folder) or not game_tools_pass(game, folder):
            failed = game
            break
    if not failed and not game_tools_pass("template", prepare_template(sha)):
        failed = "template"
    for what, command in STEPS.items():
        if not failed and not passes(what, command, REPO):
            failed = what
    if git(REPO, "rev-parse", "HEAD") != sha or not (args.no_status or is_clean()):
        sys.exit("The checkout changed during the run, so the result does not count.")
    if not args.no_status:
        post(sha, failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
