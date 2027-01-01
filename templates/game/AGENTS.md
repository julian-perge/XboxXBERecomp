# Rules for agents in this repository

The skill `sdk/.agents/skills/xbox-recomp/SKILL.md` says which document of the SDK you need. Read it before you build, check or debug this game. `git submodule update --init` fetches the SDK.

| Rule | What enforces it |
|---|---|
| No file of the game goes into a commit, a pull request or an upload, and nothing made from one. | `recomp rules` fails on most of them in a commit, and its message says what to do. A small memory dump, or an upload: nothing. |
| A name, the SHA-1 of the XBE and a limit are written once, in `tools/game`. | `recomp facts --check` fails on each place of the list `places` that says something else. `--write` writes the value there. |
| A limit of a check is the number that the owner accepted, with the words, the date and the place, or `.NotAccepted`. | `recomp rules` fails on a changed limit without a new quote. A person decides in the review whether the quote is true. |

`recomp <command>` stands for `blood run recomp.main -- <command>` in the folder of this repository.

When the owner corrects a mistake, fix it and add its rule here. Drop a rule once the mistake cannot happen.
