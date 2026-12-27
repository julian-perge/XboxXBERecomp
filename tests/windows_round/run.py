#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import argparse
import os
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent.parent / "tools"))

import windows_round as wr


def script(*modes: str) -> str:
    cases = "".join(f"    {m}) shift; check_{m} ;;\n" for m in modes)
    return f'case "$MODE" in\n{cases}    *) echo usage; exit 2 ;;\nesac\n'


def plan(only: list[str] | None = None) -> list[wr.Step]:
    return wr.plan(argparse.Namespace(urbz_city=True, only=only))


BUSTINOUT = script("build", "household", "launcher", "perf", "ab")
URBZ = script("build", "city", "display", "launcher", "ab")


class Problems(unittest.TestCase):
    def test_a_round_of_modes_that_exist_has_none(self) -> None:
        self.assertEqual(wr.problems(plan(), {"bustinout": BUSTINOUT, "urbz": URBZ}, None), [])

    def test_a_mode_that_the_game_removed_is_named(self) -> None:
        old = script("build", "display", "launcher", "ab")
        found = wr.problems(plan(), {"bustinout": old, "urbz": URBZ}, None)
        self.assertEqual(len(found), 1)
        self.assertIn("Bustin' Out has no mode household", found[0])

    def test_a_script_without_a_mode_list_fails(self) -> None:
        self.assertTrue(wr.problems(plan(), {"bustinout": "", "urbz": URBZ}, None))

    def test_only_that_matches_no_step_fails(self) -> None:
        only = ["bustinout display"]
        found = wr.problems(plan(only), {"bustinout": BUSTINOUT, "urbz": URBZ}, only)
        self.assertEqual(found, ['--only "bustinout display" matches no step'])


class Bash(unittest.TestCase):
    def test_the_shell_setting_of_claude_code_does_not_change_it(self) -> None:
        with (
            mock.patch.dict(os.environ, {"CLAUDE_CODE_GIT_BASH_PATH": sys.executable}),
            mock.patch.object(Path, "exists", return_value=True),
        ):
            self.assertEqual(wr.bash(), r"C:\msys64\usr\bin\bash.exe")


if __name__ == "__main__":
    unittest.main()
