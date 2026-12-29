# Rules for agents in this repository

These mistakes happened more than once. Each rule names what stops the mistake. A rule with "Nothing" in the second column is a judgment call, so read it before you write or run something.

| Rule | What enforces it |
|---|---|
| Show an error to the player with `app::ShowError` and ask with `app::Ask`, both in `runtime/app/message.h`. A message box of your own hangs an unattended start, because nobody closes it. | `tests/rules/run.py` fails on a message box in another file of `runtime`. |
| A rule of the vertex programs that both the generated shader (`runtime/gpu/shaders.cpp`) and the stand-in shader (`runtime/gpu/stand_in.cpp`) need is written once: the microcode and the start values in `runtime/gpu/vertex_program.h`, a calculation in the HLSL that `SharedHlsl()` returns. | Both files get a decoded `VertexInstruction`. `tests/stand_in/run.py` compares the two shaders, on macOS only. |
| A fix comes with the program that proved it, in `tests/`. A proof in a scratch folder or in a comment does not run again. When no test can hold the fix, a line `Untested: ...` in the commit message says why and where the proof is. | `tests/rules/run.py` fails when a commit that fixes an issue changes `runtime` or `tools` and its branch adds no line to `tests` and removes none from a `known_mismatches.toml`. Nothing checks that those lines test the fix. |
| A test fails when it compared nothing. | In `tests/stand_in`, `Finish` fails a group in which a shader never ran for a vertex or nothing was drawn. In another test: nothing. |
| `tools/windows_round.py` calls only modes that `tools/check_windows.sh` of the game has. | `problems()` in `tools/windows_round.py` stops the round before it builds. `tests/windows_round/run.py` checks that. |
| A cause in an issue or a pull request names the run that showed it, or says that it is a guess. A timed run that failed says what else ran on the computer at that time. | Nothing. |

`uv run tests/run.py` runs these checks and every test that this computer can run. A merge into `main` needs them to pass on the Windows PC and on the Mac: the commit statuses `recomp-build/windows` and `recomp-build/macos` cover the build of both games and this command. No GitHub workflow runs them.

When the owner corrects a mistake, fix it and add its rule here. Enforce the rule with a type, one shared function or a check when that is possible, and drop the rule once the mistake cannot happen.
