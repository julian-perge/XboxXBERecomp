# Rules for agents in this repository

The skill `sdk/.agents/skills/xbox-recomp/SKILL.md` says which document of the SDK you need. Read it before you build, check or debug this game. `git submodule update --init` fetches the SDK.

| Rule | What enforces it |
|---|---|
| No file of the game goes into a commit, a pull request or an upload: no disc image, no `default.xbe`, nothing of `assets` or `generated`, no picture of a frame. | `.gitignore` leaves the folders out. `recomp rules` fails on a file that starts like an XBE or a disc image, on a picture, a sound and a film, and on a file above 1 MB. `tools/media.toml` names the files that are none of the game, each with a reason. For a smaller memory dump: nothing. |
| A name, the SHA-1 of the XBE and a limit are written once, in `tools/game`. | `recomp facts --check` fails on each place of the list `places` that says something else. `--write` writes the value there. |
| `build.sh` and `build.bat` hold only the values of this game. The rest belongs into the scripts of the SDK. | `recomp rules` compares them with the ones of the template. |
| `workspace.blood` and `package.lock` are the ones of the SDK that `sdk` pins. | `recomp pins` fails on a difference. |
| Each function that `src/game` replaces has a row in `docs/deviations.md`. | `recomp docs` fails without it. |
| A limit of a check is the number that the owner accepted, with the words, the date and the place, or `.NotAccepted`. | `recomp rules` fails on a changed limit without a new quote. A person decides in the review whether the quote is true. |
| A document names only commands, modes, switches and files that are there. | `recomp rules` fails on the line. |

`recomp <command>` stands for `blood run recomp.main -- <command>` in the folder of this repository.

When the owner corrects a mistake, fix it and add its rule here. Drop a rule once the mistake cannot happen.
