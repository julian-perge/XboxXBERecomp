# Rules for agents in this repository

The skill `xbox-recomp` ([.agents/skills/xbox-recomp/SKILL.md](.agents/skills/xbox-recomp/SKILL.md)) says which document you need to make, check or debug a game on this SDK. Read it before you start such work.

These mistakes happened more than once. Each rule names what stops the mistake. A rule with "Nothing" in the second column is a judgment call, so read it before you write or run something.

| Rule | What enforces it |
|---|---|
| Show an error to the player with `app::ShowError` and ask with `app::Ask`, both in `runtime/app/message.h`. A message box of your own hangs an unattended start, because nobody closes it. | `recomp rules` fails on a message box in another file of `runtime`. |
| A rule of the vertex programs that both the generated shader (`runtime/gpu/shaders.cpp`) and the stand-in shader (`runtime/gpu/stand_in.cpp`) need is written once: the microcode and the start values in `runtime/gpu/vertex_program.h`, a calculation in the HLSL that `SharedHlsl()` returns. | Both files get a decoded `VertexInstruction`. The test `stand_in` compares the two shaders, on macOS only. |
| A fix comes with the program that proved it, in `tests/` or in a Blood test. A proof in a scratch folder or in a comment does not run again. When no test can hold the fix, a line `Untested: ...` in the commit message says why and where the proof is. | `recomp rules` fails when a commit that fixes an issue changes `runtime` or `tools` and its branch adds no line to a test and removes none from a `known_mismatches.toml`. A line that only moved is not a new one. Nothing checks that those lines test the fix. |
| A test fails when it compared nothing. | A command of `recomp` cannot make a pass from a count of 0 (`Verdict.passed` in `tools/blood/core/verdict.blood`). In `tests/stand_in`, `Finish` fails a group in which a shader never ran for a vertex or nothing was drawn. In another test: nothing. |
| A new tool or test is Blood, in `tools/blood`. A commit adds no script, such as `.py`, `.sh`, `.ps1`, `.ts`, `.js` or `.fish`, under `tools` or `tests`. | `recomp rules` fails on the commit that adds one, also under a new name or in a merge commit. It also fails on a script anywhere in the repository that is not on the list of the ones that stay, `rules.kept` in `tests/README.md`. |
| A limit of a check is the number that the owner accepted. Its record in `tools/game` of the game quotes who accepted it, when and where, or says `.NotAccepted`. | `recomp rules` fails on a changed or removed limit without a new quote that the commit message names. A person decides in the review whether the quote is true. |
| A criterion leaves a table of checks in `tools/game` of the game only when the owner accepted that. | `recomp rules` fails on a removed or renamed row without a line `Accepted: <place>, <date>: <id>` in the commit message. A person decides in the review whether the line is true. |
| Shaders that a start compiles cost no run. All checkouts of a game on one computer share a shader cache, and only a warm start decides a row that a compile slows. The owner accepted the stop while the shaders compile in the first start (2026-12-31), so do not work on it. A stop in a warm start fails. A new kind of judge says in `Judge.is_slowed_by_a_compile` whether it is one. | `Stage.fill` links to the cache, and the table of a game has no other place for one. A judge that is not in `Judge.is_slowed_by_a_compile` does not compile. The faults `shader_cache_of_each_build` and `cold_*` in `tests/mutations`. A person decides in the review whether a judge is on the right side. |
| A test of the table comes with a fault that it catches, in `tests/mutations`. A test that also passes with its bug put back proves nothing. | `recomp rules` fails on a C++ program or a Blood test of the table without such a file, and `recomp mutations` plants each fault. |
| `recomp round` calls only modes that `recomp check --list` of the game names. | `problems()` in `tools/blood/core/round.blood` stops the round before it builds. The test `round` checks that. |
| A document or a skill names only commands, modes, switches and files that are there. A file of a game is `<game>/tools/...`, and one of an older commit is `<commit>:<path>`. A section that starts with `> **History.**` is left out. | `recomp rules` fails on the line. It reads the code of the text and no other words. It also fails when a branch has more of these markers than its base. |
| No file and no commit holds a private name: a home folder, a computer, an account, or a tool that only the owner has. | `recomp rules` with `RECOMP_PRIVATE_NAMES=<file>`, a list outside the repository with one name for each line. It also reads the messages, the author and the committer of each commit, and what a merge itself changes. `recomp status macos` runs it with the list of the variable, or with `recomp/private-names.txt` in `$XDG_CONFIG_HOME` or in `~/.config`, and its report names the list or the places without one. Without the list the rule is `not run`, as on GitHub, so the owner also runs it before a push. A commit that was public before is an exception in `tools/blood/core/private.blood`, with its whole hash and a reason. |
| The template stays a game that GitHub can judge. Another address in its config or its `src`, or a change of the stand-in itself, gives its stand-in another SHA-1, and `tools/game/values.blood` of the template names it. | `recomp facts --check` and `recomp check build` fail, and `facts.xbe` prints the new SHA-1. A value of the config without an address, such as `partitions`: nothing. |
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
