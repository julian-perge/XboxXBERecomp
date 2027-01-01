# Rules for agents in this repository

The skill `xbox-recomp` ([.agents/skills/xbox-recomp/SKILL.md](.agents/skills/xbox-recomp/SKILL.md)) says which document you need to make, check or debug a game on this SDK. Read it before you start such work.

These mistakes happened more than once. Each rule names what stops the mistake. A rule with "Nothing" in the second column is a judgment call, so read it before you write or run something.

| Rule | What enforces it |
|---|---|
| Write a rule of the vertex programs once: the microcode in `runtime/gpu/vertex_program.h`, a calculation in the HLSL that `SharedHlsl()` returns. | The test `stand_in` compares the two shaders that use it, on macOS only. It does not find a second copy. |
| A fix comes with its test. When no test can hold it, the commit message says why in a line `Untested: ...`. | `recomp rules` fails on a fix without either. Nothing checks that the test holds the fix. |
| A test fails when it compared nothing. | A command of `recomp` cannot make a pass from a count of 0 (`Verdict.passed` in `tools/blood/core/verdict.blood`). In `tests/stand_in`, `Finish` fails a group in which a shader never ran for a vertex or nothing was drawn. In another test: nothing. |
| A new tool or test is Blood, in `tools/blood`. | `recomp rules` fails on a commit that adds a script, and on a script that is not on the list of the ones that stay. |
| You cannot change a limit of a check or take out a criterion, both in `tools/game` of a game. Report the measured value and ask the owner. The commit message names the answer: `Accepted: <place>, <date>`, and `: <id>` behind it for a criterion. | `recomp rules` fails without that line, and for a limit without a new quote in its record. A person decides in the review whether the quote is true. |
| The stop while the shaders compile in the first start is accepted (2026-12-31), so do not work on it. A stop in a warm start fails. | The checks start again with a warm shader cache by themselves. The [README](README.md#tools) says how. |
| Write no private name into a file or a commit message: no home folder, no computer, no account, and no tool that only the owner has. | `recomp rules` with the list of names of the owner, `RECOMP_PRIVATE_NAMES=<file>`. Run it before a push. On GitHub the rule is `not run`, because the list is not there. |
| A tool sends a signal only through `tools/blood/host/signal.blood`, because a wrong number ends every program of the user. | A unit test fails when another file sends one. |
| A cause in an issue or a pull request names the run that showed it, or says that it is a guess. A timed run that failed says what else ran on the computer at that time. | Nothing. |

`blood run recomp.main -- rules` runs the checks of this table that search the source and the commits. `blood run recomp.main -- test` runs every test that this computer can run, and then `blood run recomp.main -- mutations` plants the faults.

A merge into `main` needs three results on the head of the pull request:

- `recomp-build/windows` and `recomp-build/linux` come from `.github/workflows/build.yml`. Each covers a build of both games and of `templates/game`, the Blood checks, `recomp rules`, `recomp facts`, `recomp pins`, `recomp test` and `recomp mutations`. In each built game it also runs the tests of the tools, `facts` and `pins` with the values of that game, and in the template `recomp check build`. In a pull request of a game, also one that changes only documents, the Linux job runs `recomp docs` and `recomp rules`. The Blood checks are `blood --frozen check`, `lint`, `test` and `build recomp.main`, and `recomp compare`, which holds each ported tool to its old one. The games build with a stand-in XBE (`recomp xbe stand-in`), because no game file leaves the owner's computers. A pull request that changes only documents skips the builds.
- `recomp-build/macos` is a commit status. Push the head, then run `blood run recomp.main -- status macos` on a Mac that has both games and a working `gh` login. It builds them from the real XBE, runs the Blood checks and the tests, and posts the status. GitHub's Macs cannot do this: the stand-in shader test fails on their GPU ([#204](https://github.com/julian-perge/XboxXBERecomp/issues/204)).

A stand-in does not show a fault that only the bytes of a real game trigger in `xbe_recomp`. The macOS status is the one check before a merge that does.

Merge with `gh pr merge <number> --auto --merge --match-head-commit <SHA>` and the SHA that was verified. The command fails when the head is another commit by then. After it, wait with one background command, `gh pr checks <number> --watch --fail-fast`, and end the turn. It ends at the first red check or when all are green.

When the owner corrects a mistake, fix it and add its rule here. Enforce the rule with a type, one shared function or a check when that is possible, and drop the rule once the mistake cannot happen.

## Code Review Rules

Report only what a user or a later check would meet, with the file, the line and the input that shows it. Report these as high priority:

- **A check that compared nothing.** A test, a judge or a command that passes with an empty list, a missing file, a skipped system or a count of 0. The same holds for a check that is `not run` where its table says that it runs.
- **A loosened test, limit or guard.** A larger tolerance, a longer wait, one more try, a wider match, a deleted case or a deleted fault. It needs the cause that a run showed, in the commit message or the pull request.
- **A limit without words of the owner.** A new or changed limit needs a quote with who, when and where, or `.NotAccepted`. Say when the quoted text does not name the number.
- **A fix without its test.** The test must fail when the fix is taken out. A planted fault in `tests/mutations` shows that.
- **A private name or path.** A home folder, a computer, an account, a token, or a file of a game or made from one. The repository is public.
- **A claim without its command.** "Tested", "faster" or a cause in the pull request or a commit, without the command or the run that showed it. A guess must say that it is one.
- **An error that a caller cannot see.** A swallowed failure, an exit code of 0 after one, or a message that names another cause than the real one.

Do not report style, names or missing comments.
