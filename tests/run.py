#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Runs every test of tests/*/run.py that this computer can run, and fails when one fails.

  uv run tests/run.py [NAME ...]

NAME is a folder of tests. Without one, every folder runs, also a new one.
"""

import argparse
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ONLY_ON = {
    "mac_app": "darwin",
    "mac_package": "darwin",
    "shader_oracle": "win32",
    "stand_in": "darwin",
    "windows_paths": "win32",
}


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    tests = {path.parent.name: path for path in sorted(HERE.glob("*/run.py"))}
    parser.add_argument("name", nargs="*", choices=[*tests, []], metavar="NAME")
    names = parser.parse_args().name or list(tests)
    failed = []
    not_run = []
    for name in names:
        platform = ONLY_ON.get(name, sys.platform)
        if platform != sys.platform:
            not_run.append(f"{name} (needs {platform})")
            continue
        print(f"== {name}", flush=True)
        start = time.time()
        code = subprocess.run(["uv", "run", tests[name]], check=False).returncode
        print(f"{'FAIL' if code else 'PASS'} {name}, {time.time() - start:.0f} s", flush=True)
        if code:
            failed.append(name)
    if not_run:
        print(f"NOT RUN on {sys.platform}: {', '.join(not_run)}")
    ran = len(names) - len(not_run)
    if failed:
        print(f"FAIL: {', '.join(failed)}")
    else:
        print(f"{'PASS' if ran else 'FAIL'}: {ran} of {len(names)} tests ran")
    return 1 if failed or not ran else 0


if __name__ == "__main__":
    sys.exit(main())
