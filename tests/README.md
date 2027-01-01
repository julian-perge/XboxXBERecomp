# Tests

```
blood run recomp.main -- test
```

This runs every test of the table `tools/blood/live/table.blood` that this computer can run, and ends with one line for each. `blood test` in the root runs the tests of the tools in `tools/blood`. A merge into `main` needs both to pass on Windows, Linux and macOS, because `recomp-build/windows`, `recomp-build/linux` and `recomp-build/macos` cover them ([AGENTS.md](../AGENTS.md)).
Name tests to run only those, such as `blood run recomp.main -- test memory files`. A test that is named twice runs twice.

A game can have checks that no other game needs. Each is a program in the package `own` of the game, in the folder `own` beside the folder of its values, and the field `own` of the values names it. `recomp test` in the game starts `own.<name>.main` for each of them, and `recomp test own.<name>` starts one alone. Such a program ends with `host.report.ended`, so that `recomp test` can read its record. A program in that folder that the values do not name fails.
`--part K/N` runs share K of N. The N shares together run each test once, and the verdict line names the share. On GitHub each share has a job, and the list `test-parts` of `build.yml` sets their number for each system.

A row of the table is a C++ program with its sources, or a Blood test in `tools/blood/live/own`. A folder here without a row fails the run, and so does a row without its files. A test that needs another system is `not run`, and nothing else is: a missing program is a failure.
The tests run side by side. One with time limits that a busy computer breaks has `turn: .Alone` in its row, and runs after the others.
A check judges no row in time of a real game while a compiler, a Blood build or another game runs on the computer. For a made-up game, only such programs in the folder of its test count, which is the folder above its checkout. A program that was started through a link to that folder counts too, and so does one with another letter case in its path on macOS and Windows. The record of the start names the others in `not_counted`. A game is made up when its values name the SHA-1 of the text `a made-up XBE` and `assets/default.xbe` of its checkout is that text, so no option can do this for a real game.
The exit code is 0 for a pass, 1 for a failure, 2 for a name that no test has, and 4 when nothing ran.

The two shader tests and the x86 oracle compare a part of the SDK with an independent implementation. The others check what a part does.
The shader oracle runs on Windows only and the stand-in test on macOS only, so a run on one computer alone does not check a shader change.

## Stand-in XBE

```
blood run recomp.main -- test stand_in_xbe
```

It checks that `xbe_recomp` translates the file that `recomp xbe stand-in` writes for a made-up game, with a function at each address that a config or a source file names.
Run it before you merge a change in `tools/blood/core/stand_in.blood` or in the config that `xbe_recomp` reads. It needs `blood`, `clang`, `cmake` and `ninja` on PATH.

## A long chain of configs

```
blood run recomp.main -- test config_chain
```

It checks that `recomp xbe to-pe` reads 2000 configs that each include the next with at most 500 MB of memory. It runs on Linux only, where `ulimit -v` limits the memory of a program.
Run it before you merge a change in how `tools/blood/recomp/xbe.blood` reads includes.

## XDK signatures

```
blood run recomp.main -- test xbe_symbols
```

It checks which signature folder `xbe_symbols` takes for an XBE: the one of its build, else the one of the nearest build, and an error when there is none. It also checks that a file that cannot be written is an error. The XBE is a stand-in, and `xbe_symbols --sign` makes its signatures.
Run it before you merge a change in `tools/symbols/main.cpp`. It needs `blood`, `clang`, `cmake` and `ninja` on PATH, and the network for its first build.
With `RECOMP_RECORDS`, it also scans the XBE of The Sims: Bustin' Out (build 5558) with the signatures of the builds 4831 and 5849 alone, which must find 187 functions and 12 data addresses. Without the variable, the output says that this part did not run.

## Exit codes of a built game

```
blood run recomp.main -- check exit-codes <program> <folder with its XBE>
```

It starts the built program of a game and checks how it ends: 20 without a disc, 23 without a display (Linux only), and 22 without game code. The test `exit_codes` covers 20 and 21 for each kind of disc, with the disc check alone.
The program runs from a copy without its `compiler` folder, so it never runs the XBE. The action `build-game` calls it with the stand-in XBE after each build on GitHub.

## Build scripts

```
blood run recomp.main -- test build_sh build_bat build_again build_again_bat
```

`build_sh` and `build_bat` run `build.sh` and `build.bat` of the SDK with the callers of both games and of the template, beside the scripts that each of them had before. A stand-in (`tests/build_sh/stand_in.cpp`) takes the place of `cmake`, `ninja` and `clang` and logs each call, so nothing is built. The old and the new script must end with the same exit code, print the same, make the same calls and write the same `config/game.toml`. The wanted differences are the `WantedChange` values of each test: the old script with that change must do what the new one does.
The old scripts come from the last commits that had them, which the tests fetch from GitHub into `out/compare`. `build_bat` runs on Windows only. On Linux and macOS, `build_sh` shows Linux, macOS and MSYS2 with a stand-in for `uname`. On Windows it shows only MSYS2, and leaves out the cases in which a program is missing. The Urbz runs only the cases for its config, because its old scripts were the ones of Bustin' Out with other names, which the tests check.

`build_again` and `build_again_bat` show that a build folder never keeps an object of another compiler. They build a tiny game with a downloaded library (`tests/build_again`) with the real `cmake`, `ninja` and `clang`. The stand-in only answers `--version` and passes each other call on. Between the builds the test changes the version or the path of the compiler, removes the note, or cuts a build off. After each build it counts the objects that are older than its start. Then it makes the tiny game a Git repository, and checks the commit in the note after a commit, a change that no commit holds, a change during the build, and a build that fails. After a build that links the program again, the library must not be older than it. The tiny game makes its library with `cmake/XbeGameCode.cmake`, as the real ones do. `build_again` runs `build.sh` on every system, and `build_again_bat` runs `build.bat` on Windows. There it also builds with another `certutil` first on the PATH, as MSYS2 has one, and with a program that nobody can read: that build must fail with a message, because its note cannot name the program.

Run all four before you merge a change in one of the four scripts.

## Old tools beside their Blood ports

```
blood run recomp.main -- compare [TOOL] [CASE]
```

For each case of `tools/blood/recomp/cases/<tool>.blood`, it runs the old tool and the new one on the same game folder. It compares the exit code, stdout, stderr and the written files. The old tool runs from a checkout of the last commit that has it, which `compare` fetches from GitHub into `out/compare`, so the file can be gone from the tree. It needs `uv` and `git`. One call takes one tool, or all of them without a name. A second name is the name of a case.

- The output of the old tool must be the record `tests/compare/<tool>/<case>.json`. The new tool must give that record too, except for the differences that the case lists with their old text, new text and reason.
- `--record` writes the record of a case that has none. A record does not change after that: a changed one fails, because the old tool does not give it.
- A case with a file from a game needs `RECOMP_RECORDS`, a folder outside the repository that holds the file and the record. It is `not run` when the variable is not set. A file that is too large to copy stays there, and the words of the case name it as `{records}/<path>`.
- A case with `disk` needs a disk on which `a` and `A` are one name, or one on which they are two. `compare` asks the disk, and the case is `not run` on the other kind.
- `--time` runs each side of the cases with `timed: true` 5 times in turn. It fails when the median of the new tool is above the one of the old tool, or when the two did not both run.
- A tool of a game names it in `game`. Its checkout is that game with the SDK that the commit pins in `sdk`.
- `prepare` is a command of `recomp` that both sides run first in their folder, such as `xbe stand-in {game}`.
- `texts` lists the written files that are compared as text, because they name the game folder. Its folder becomes `{game}` in them. On Windows, the line ends that Python puts into the text of the old tool do not count. The ones of the new tool count on every system.
- A wanted difference with `one_line` names one line of the output, which must stand there exactly once, or as often as `times` says. An empty new text takes the line away. The rest must be equal.
- `history` makes the game folder a Git repository, from commits that the case lists.
- `.SymbolicLink` as the content of a file makes a symbolic link, also one to nothing. Its case names macOS and Linux in `systems`, because the tools make no link on Windows.
- `site` lists the pages of a made-up site. Both sides reach it through the variable `http_proxy`, so a case with an `http` link needs no network.
- `bridge` starts hosts of `tests/bridge` beside each side, for a client that needs a game that runs. The process of the host NAME is `{pid.NAME}` in the words and in the record.
- The cases of all tools run beside each other, one for each processor and each in a folder of its own, so a case must not need a fixed port or folder that another one uses. The report keeps the order of the list. `--time` runs them one after the other.
- `compare judge` starts no old tool. In the folder of a game, on Linux or macOS, it judges the kept runs of the old checks again with the tables of the game for that system, one case for each mode. An old run that kept only the printed lines is `not run`. `RECOMP_RECORDS` holds the runs and their results in `old`. A row that contradicts its old result fails the case, and so does a replay that agrees with no result on the files of its own run. Without the variable, or without a table in the game, it is `not run`.
- A PNG in the written files has the size and the hash of its pixels.
- `through` puts a program before both commands, which sets the scene and then runs them. `{stand_ins}` in it is the program of `tools/blood/stand_ins`: it makes release packages, and it stands in for RecompLauncher, a game with only its setup step, `limactl`, `hdiutil` and `pgrep`.
- `systems` names the systems that can run the case. On another one it is `not run`.
- `program_of_the_old_tool` names a program that only the old tool needs, such as `7z`. Without it the case is `not run` with that reason. On GitHub it fails.
- `walks_bustinout` and `walks_urbz` drive the walk functions of the old drivers and the new walk with the same list of answers and compare the calls to the bridge. The other cases of these tools read the calls of real walks, from `$RECOMP_RECORDS/walks/bustinout/{household,launcher,ab,speed}-walk.log` and `$RECOMP_RECORDS/walks/urbz/{scene,speed}-walk.log`.
- A new tool is one file in `tools/blood/recomp/cases` and one line in `all.blood` there.
- The x86 oracle and the stand-in shader test are no cases, because one run of both sides takes more than a minute. Before the old tests went, both sides gave the same texts and files with the seeds 1 and 7. Git has the old tests as `64442d3:tests/x86_oracle/run.py` and `64442d3:tests/stand_in/run.py`.

- `release_bustinout` and `release_urbz` run in `stand_ins release-scene <game> <options> <command>`. It makes a Git checkout with made-up builds and packages, whose programs have real ELF, PE and Mach-O headers, and puts programs of its own before `cmake`, `ldd`, `ditto`, `podman`, `gh` and a part of `git` and `uv`. The command runs with the umask 022, and `7z` with 4 threads, so the record does not depend on the computer. After the command it prints the names, modes, links and content of each package, and the call of each such program. `--fault` puts one fault into the scene.

## A release of a game

```
blood run recomp.main -- release pack [linux|windows|mingw|macos]
blood run recomp.main -- release check <package>...
blood run recomp.main -- release build <tag>
blood run recomp.main -- release publish <tag>
```

These run in the folder of a game. `release` in `tools/game/values.blood` holds the text of `assets/PUT_YOUR_GAME_HERE.txt`, the largest executable and the oldest macOS.

- `pack` packs a build into the package of its system. The files of a package have the time of the commit and one order, so two packs of one build are the same bytes. The macOS app is signed before it is packed, and a signature has a time of its own.
- `check` compares the files of a package with `tools/release/<system>-files.txt` of the game, and the libraries of the program with `linux-needed.txt`, `windows-imports.txt` or `mingw-imports.txt`. `--record` writes these lists. It reads the oldest system that the programs ask for, the modes, the end of each link, the kind of each command of `compiler`, `recomplauncher.json` and the XBE that the program was built from. On Windows the programs of `compiler` must find each DLL beside them or in Windows. Only a Mac checks the signature.
- `build` first runs the modes of `recomp check` that have no pass in the ledger for this commit, and always `tools`, `package` and `firststart`. It says which modes come from the ledger, and it ends at the first one that fails. It refuses while Blood does not judge each criterion of the modes of this system, and on a Linux with a newer glibc than the oldest system of the package. A signal ends the container and each program of the build, and one that ignores SIGTERM gets SIGKILL after 10 seconds. `out/dist/<tag>/commit.txt` is written last. It names the commit, and for each package its SHA-256 and whether it was built there or given. A folder without that file is emptied by the next `build`.
- `publish` needs a HEAD that is `origin/master` without changes, and looks again directly before the upload. It does not see a new file that Git does not track. It builds nothing when `out/dist/<tag>` holds the packages of HEAD, and each package must have its SHA-256 of `commit.txt`. A package that was given must be named again with the same bytes. A line `NOT CHECKED` at the end of `build` and directly before the upload names each package that was given or built for another system, because no mode ran on it. `--dry-run` prints the commands of `gh` instead of the upload, and `--draft` leaves the release a draft.

- `build` and `publish` refuse a version without a pass of `speed`, one for each system whose package is in the release. They do not start `speed`. The pass is in the ledger of this computer, or in a copy of `passes.jsonl` of another one, which `--passes <FILE>` names. The option can stand more than once. A pass counts for its game, its commit and its SDK, and for a later commit that changes only documents. Over all these ledgers the newest run of `speed` decides, and of two runs in the same second the one that did not pass. The refusal names the system, the command and the place of the file there. `build --record` makes no release, so it does not ask.

`test release` runs `build`, `check` and `publish --dry-run` in made-up checkouts of `stand_ins release-scene`: without a pass of `speed`, with a package that was given, a package for another system, packages of an older commit, a finished folder that was changed, a commit during `publish`, a signal during the build, a program that ignores it, a half-finished folder, a compiler that is a link to itself, and a newer glibc. It runs on Linux only, and `--emulated` gives it the way through `podman`.

Each signal that the tools send goes through `tools/blood/host/signal.blood`. It refuses 0, 1 and each number that is no pid, because `kill -- -1` ends every program of the user. A unit test fails when another file sends one.

## The macOS status

```
blood run recomp.main -- status macos [--games DIR] [--no-status]
```

It builds both games at their default branch with this commit, runs the tools in each game and in the template, runs the steps of the jobs `tests`, `compare` and `mutations` of `system.yml`, and posts `recomp-build/macos` for the commit. The report has a line for each step, and a step that did not run fails it.

- It needs the files of the games in `DIR/bustinout-recomp/assets` and `DIR/urbz-recomp/assets`. `DIR` is by default the folder that holds the primary checkout of this repository.
- The commit must be on GitHub, the checkout must have no changes, and `gh` must be logged in. With `--no-status` it needs none of the three and posts nothing.
- It clones the games into `out/games`, where a second run is incremental. The log of a step is `out/<step>.log`.
- It runs `recomp rules` with the list of private names that `RECOMP_PRIVATE_NAMES` names. Without the variable it takes the first list that is there: `recomp/private-names.txt` in the folder that `XDG_CONFIG_HOME` names, then `~/.config/recomp/private-names.txt`. The row `status.rules` of the report names the list that it read, or the places where none was. The last lines of a log that it prints show `***` for a name of the list.
- It posts nothing when the checkout changed during the run, and when a game folder cannot be prepared.
- The steps are in `tools/blood/core/status.blood`. A step that only the workflow or only that file has fails `blood test`, and so does a condition, a key or a shell that lets a workflow of GitHub pass over a check.

## Rules

```
blood run recomp.main -- rules
```

It searches the source and the commits of the branch for what `AGENTS.md` forbids, and each finding names what to use instead. It needs the history of the branch, so it fails in a shallow clone.
`--root <checkout>` checks another checkout, and `--base <commit>` names the commit that the branch started from (default: the merge base with `origin/main` or `origin/master`).

A game has only `rules.kept`, `rules.callers`, `rules.fixtures`, `rules.media`, `rules.named`, `rules.history`, `rules.private` and `rules.limits`, because the others are for the source of the SDK.

- `rules.calls`: a message box, `std::_Exit` or a wait on an atomic in `runtime`, outside the one file that may have it.
- `rules.fixes`: a commit that fixes an issue needs a new line in a test of its branch, or a line `Untested: ...`. A test is a file in `tests`, a file in `tools/blood/live/own` or a `*_tests.blood`. A line that only moved to another test does not count. A line less in a `known_mismatches.toml` counts too. Put the program that proved the fix there, because a proof in a scratch folder or in a comment does not run again. Nothing checks that the new lines test the fix.
- `rules.scripts`: no commit adds a script under `tools` or `tests`. A script ends with `.py`, `.sh`, `.bat`, `.ps1`, `.ts`, `.mts`, `.cts`, `.js`, `.mjs`, `.cjs` or `.fish`, in any letter case.
- `rules.kept`: the script files of the repository are the ones on the list in `tools/blood/core/rules.blood`. In the SDK `.github/docs_only.sh` stays, with `build.sh` and `build.bat` in the root and in the template. In a game only its `build.sh` and `build.bat` stay. A file that starts with `#!` is a script too, whatever its name is.
- `rules.faults`: each C++ program and each Blood test of the table has a planted fault. A test that also passes with its bug put back proves nothing.
- `rules.callers`: `build.sh` and `build.bat` of a game are the ones of `sdk/templates/game`, except for the values of `GAME_EXE`, `GAME_TITLE` and `CONFIG_RULE`. Only a game has this rule.
- `rules.fixtures`: a file in `tests/compare` that is no record, and a file that starts like an XBE or an Xbox disc image, needs an entry in `tests/compare/FIXTURES.toml` with the command that made it:

```toml
[[fixture]]
file = "tests/compare/<tool>/<name>"
command = "<the command that made the file>"
```

- `rules.media`: no tracked file is a picture, a sound or a film, by its name or by its first bytes, and none has more than 1,000,000 bytes. The same holds for each file that a commit of the branch adds or changes, also when a later commit takes it out, because the history keeps it. The rule does not see media inside an archive, a format whose first bytes it does not know, or a file that Git does not track. A file that is none of a game can stand in `tools/media.toml` of its repository, with a reason of at least 20 letters:

```toml
[[file]]
file = "<path of the file>"
why = "<what it shows and where it is used>"
```

- `rules.named`: each Markdown file outside `third_party` names only what is there. The rule reads the text between backticks, the lines of code blocks and blocks of HTML with code. In them it looks for three things:
  - Each command of `recomp` in the line, with its options. A placeholder such as `<mode>` stands for every command there, and one of them must take the options behind it. In a game, a mode behind `recomp check` must be one of that game.
  - Switches that start with `XBE_`, `RECOMP_`, `RECOMPLAUNCHER_` or the prefix of the game. A source must read them, and a test, a stand-in or `tools/game` does not count.
  - Paths below a folder of the repository or of its SDK, and other paths with the ending of a source or a document. A bare file name counts only for a tool, such as `check.blood`. `<commit>:tools/a.sh`, a file as Git names it in an older commit, must be in the history.

  Two things are left out:
  - `<game>/tools/a.sh`, or any other path that starts with a placeholder.
  - The text below a quote that starts with `> **History.**`, up to the next heading of the same level. Below the title of a document, that is the whole document.
- `rules.history`: a branch has no more `> **History.**` markers in its Markdown files than its base. A marker can move to another document. Git keeps old text, so take it out instead of marking it.
- `rules.private`: no tracked file, no file name and no target of a symbolic link holds a name of the list that `RECOMP_PRIVATE_NAMES` names. Neither does a commit of the branch, with its message, its author, its committer and the lines that it adds. A merge counts too, with the lines that none of its parents has. The list has one name for each line, in any case of letters, and stays outside the repository. It is a text in UTF-8. A name can stand over the end of a line. A finding gives the place and the line of the list. With the list, every line of `recomp rules` shows `***` for a name, so that its output can be shown. A list that cannot be read ends the command with 1, and without the variable the rule is `not run`. The commits in `PUBLIC_BEFORE` of `tools/blood/core/private.blood` were public before, so the rule leaves them out and says so. Such an exception has the whole hash and a reason without the name.
- `rules.limits`: a commit that changes or removes a `values.Limit` in `tools/game` needs a new quote in the record, and a line `Accepted: <place>, <date>` in its message that names the quote. A limit is a `pub const` of its own with its acceptance in it. Code that takes a `values.Limit` compares with no bare number but 0 and 1. A commit that removes or renames a row of a table of checks needs a line `Accepted: <place>, <date>: <id>`.

## The values of a game

`tools/game` of a game holds its names, its hashes, its modes, its limits and the places that repeat one of them. In this repository, `templates/game` stands in for the game.

```
blood run recomp.main -- facts --check
blood run recomp.main -- pins
```

- `facts --check` fails when a place says something else, when a place is gone, and when the game lists no place. A text in a comment is no place. One that stands more than once needs its number in `times`. `--write` puts the values into the places first. With the real XBE in `assets`, it also takes the hashes from the file.
- `is_stand_in: true` in the values says that the SHA-1 is the one of the stand-in, as in the template. Then `facts.xbe` makes the stand-in again from `config` and `src`, and compares it and the file in `assets` with the SHA-1. So another address in the config fails without a file of a game. A value without an address, such as `partitions`, `out` or `data_ranges`, does not change the stand-in, and only the build sees it. When you change the template or `tools/blood/core/stand_in.blood` on purpose, write the SHA-1 of the failure into `templates/game/tools/game/values.blood`. A new folder in `xdk` with a higher build changes it too.
- `test template` copies the template, and expects both `facts --check` and `check build` to fail after a change of the config. GitHub also runs `check build` on the built template.
- `pins` fails when `workspace.blood` or `package.lock` of the game is not the one of its SDK. A game that moves its `sdk` pin copies `sdk/templates/game/workspace.blood` and `sdk/package.lock`. In this repository it compares the workspace of the template with the one in the root, so a new grant goes into both.
- `pins --copy <game folder>` gives a game the two files of this SDK. The action `build-game` and `recomp status macos` do that with the default branch of each game, because its files can be older than the SDK of the pull request.

## The documents of a game

```
blood run recomp.main -- docs
```

It checks `README.md` and each `.md` file below `docs` and `tools` of a game, prints every fault with its file and line, and ends with a line for each rule:

- `docs.links`: a link to a file or a heading of the repository leads to one that is there, also when it is written as `https://github.com/<repo>/blob/master/...`. The README has no relative link, because it goes into a package without the other files. `repo` of `tools/game/values.blood` names the repository.
- `docs.ascii`: the README has only ASCII characters.
- `docs.deviations`: `docs/deviations.md` names each function that a `.cpp` or `.h` file below `src/game` replaces. It is `not run` when there is neither such a function nor that file.
- `docs.external`, only with `--external`: each outside link answers within 20 s, and not with 404 or 410. Another status than 200 is printed as a `NOTE`. It needs the network and `curl`.

The action `build-game` runs it in the Linux job of each pull request of a game, without `--external`. When the pull request changes only documents, the job runs `recomp rules` too. `--root <checkout> --repo <owner>/<name>` checks another checkout.

## Planted faults

```
blood run recomp.main -- mutations [NAME...] [--part K/N] [--not-on-github]
```

Each file `tests/mutations/<name>.toml` plants one fault that its check must catch:

```toml
check = "test.files"
file = "runtime/kernel/files.cpp"
search = "if (write && std::fflush(f->fp)) n = 0;"
replace = ""
expect = "FAIL another handle sees the whole write while the file is open"
why = "issue 97: only fclose saw that the disk was full"
```

`check` is `test.<row of the table>`, `compare.<tool>.<case>`, `unit.<name that blood test prints>`, or the name of a line of another command, such as `rules.calls`. All six keys are needed.
A fault must do no harm even when somebody changes its test, so the test of a guard asks the function that decides, and calls nothing that could act on a refused value, such as a signal to the pid 1.
A seventh key, `case`, goes only with `check = "test.<row>"`. It names the one case of a Blood test that the fault starts, and the runner calls `recomp test <row> --case "<name>"` for the run without the fault and for the run with it. The test skips every other case, and a name that no case has fails. Without the key a fault starts the whole test. A test has cases when it asks `c.starts("<name>")` before each one, as `build_sh` does. A case behind `c.starts_only_by_its_name("<name>")` is a short form of another one: only a fault starts it, and the whole test leaves it out. `speed` has "a speed with two limits" beside "a whole speed", which has seven.
The runner copies the tracked files into folders below `out/mutations`, one for each processor. It builds `recomp` once without a fault, and each folder starts with the store of that build, so `blood` compiles only what a fault changes. There it runs the check, which must pass. Faults of one check share that run. Then it writes the fault, runs the check again and takes the fault out. A test that runs alone in `recomp test` runs alone here too. The fault is caught when the named line is a `FAIL` with the text of `expect` in it, and no other line of the report changed.
These are failures too: no fault file, a search text that does not stand exactly once, a file outside the copy, a fault that does not compile, whose line ends with the first errors and the last lines of the build, and a check that fails without the fault. A check that needs another system is `not run`. The row of the test or the case of `compare` names its systems, and a check that is `not run` on one of them fails the fault.
On Linux, each program of a check may have 4 GB of addresses (`ulimit -v`), except in a test with the AddressSanitizer. Only `x86_oracle/host.cpp` raises this limit, for itself and by 4 GB, because it reserves the addresses of the guest without access. The 4 GB more are addresses and not memory.
A new file counts after `git add`. The runner builds the programs of the named tests in the checkout, unless `recomp test` built them from the same sources, and the copies take them from there.

`--part K/N` plants share K of N. The N shares together hold each fault once, and the verdict line names the share. A share without a fault fails. The faults of one case of a test stay in one share, because they share the run without a fault. The longest go first, each into the share with the least to do. `seconds` in the row of a slow test says how long one start takes, and `seconds_of_long_cases` how long one start of a long case takes. A fault whose test or case does not run on this system is `not run` with the reason, and nothing is built for it. On GitHub each share has a job, and the list `parts` of `build.yml` sets their number for each system: one more entry makes one more share. GitHub runs 20 jobs at once, also those of the games. `status macos` plants the others in one run, with `--not-on-github`: the faults whose check runs neither on Windows nor on Linux. `blood test` fails when a fault has no status that plants it. Without an option, `mutations` plants all faults. The line before the results gives the seconds of each stage.

## x86 oracle

```
blood run recomp.main -- test x86_oracle
blood run oracle.main -- [OPTIONS]
```

It checks the x86 translation of `xbe_recomp` against [Unicorn](https://www.unicorn-engine.org), a second x86 implementation.
Run it before you merge a change in `tools/recomp` or `runtime/cpu`.
It needs `blood`, `clang`, `cmake` and `ninja` on PATH.
The first run builds `xbe_recomp` from this checkout into `out/x86_oracle`.

The oracle is a program of its own, `oracle.main`, because it links Capstone and Unicorn as static libraries and `recomp` does not. `Ffi.archives` in `tools/blood/capstone` and `tools/blood/unicorn` names them, and `blood pkg fetch` checks their SHA-256. The archives of Unicorn are in the release `unicorn-2.1.4`. `.github/workflows/unicorn.yml` built them and can build them again. The published files never change, because the lock of each checkout names their SHA-256.

The test has two cases. `every run of seed 1` runs the oracle without an option and wants its exact number of snippets and runs, so change `COUNT` in `tools/blood/live/own/x86_oracle.blood` when you change the generated cases. `a planted wrong answer` runs one case with a right `host.cpp` and with one that changes `ecx`, and wants the exit codes 0 and 1.

The test `static_libraries` builds a program with the archive of Capstone, and checks that a build stops on a system without one. On Windows, Blood unpacks an archive with the first `tar` on PATH. The one of Git Bash or MSYS2 takes `D:` for a host, so run `blood pkg fetch` once from PowerShell.

`blood --frozen test x86_oracle` runs the driver of the oracle without Unicorn, on every system. Small stand-ins for Unicorn, Capstone, `clang++`, `xbe_recomp` and the host know `inc eax`, `fld` and `fistp`, and a test plants a wrong answer on one side.

A case file needs every field that the oracle reads: `name`, `code`, `state`, `memory` and `oracle` with `fill`, `xmm`, `mm`, `fcw` and `tol`. A file of sp00nznet/xboxrecomp without `oracle` is an error.

The generated runs all start with the x87 control word 0x027F. `x86_oracle/cases/x87_round_down_fistp.json` has 0x067F, which rounds down: run it with `--case` after a change to the control word. The tests of the driver run it too.

The result depends on the host CPU, because the translated code runs on it. Run the oracle on an x86-64 host and on an arm64 host before you merge.

What it runs:

- The [conformance cases of sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp/blob/37b61d5/tools/conformance/cases.py), each with its boundary inputs (`conformance.blood` in `tools/blood/core/x86`).
- 200 cases of [their fuzz generator](https://github.com/sp00nznet/xboxrecomp/blob/37b61d5/tools/diff/fuzz.py) with seed 1 (`fuzz.blood`).
- The cases of this repository (`local.blood`): x87 cases, `shld` and `shrd` with 16-bit operands, atomic instructions on an operand that crosses a 16-byte boundary, and SSE and x87 operations that are invalid and make the default NaN.
- 3000 cases of `wide.blood` with seed 1, each with three machine states. This generator covers what theirs does not: every operand width, memory operands, `bt` and its family, narrow `div` and `idiv`, `shld` and `shrd`, string instructions, the `lock` prefix, flag consumers after each flag producer, x87 with `fxch`, SSE and MMX.

How it works: all snippets go into one XBE. `xbe_recomp` translates it, and the output is compiled with `host.cpp` against `runtime/cpu/x86_ops.h`, with the compiler flags of a game build. Unicorn runs the same bytes from the same machine state. The oracle then compares the eight registers, CF, PF, ZF, SF, OF and DF, the x87 stack top, the x87 registers and the condition bits C3, C2 and C0, the MMX registers, the XMM registers, and each memory byte that changed.

It does not compare: AF, a flag that the instruction leaves undefined, the x87 exception flags, the x87 tags, C1, and the status bits of MXCSR. A fuzz snippet stops before an instruction that reads an undefined flag.

The output gives the count of instruction forms that ran (939 with the defaults). A form is a mnemonic with its operand kinds, such as `rcl r32,imm`. Look at this number when you change a generator: a green run proves only the forms it ran.

### Result

`PASS` and exit code 0 mean that every mismatch is in `known_mismatches.toml`. `FAIL` and exit code 1 mean that a mismatch is new. For a new mismatch the oracle prints the snippet, the first instruction after which the states differ (`>>`), and the values. It writes each case to `out/x86_oracle/failures` in the case format of sp00nznet/xboxrecomp, and `--case <file>` runs such a file again.

| Option | Use |
| --- | --- |
| `--only <text>` | Run only the snippets whose name holds the text, and print the known mismatches in full |
| `--case <file>` | Run only this case file |
| `--seed N`, `--wide-cases N`, `--reference-cases N` | Change the fuzz run |
| `--recomp <path>` | Test an `xbe_recomp` that is already built |
| `--show N` | Examples to print for each mismatch (default 2) |
| `--states <file>` | Write what Unicorn and the recompiled code left after each run |

### When a mismatch is new

1. Find which side is wrong. The Intel manual or a native run on an x86 PC decides. Unicorn is wrong in some cases.
2. `xbe_recomp` is wrong: fix it, or open an issue and add a `[[known]]` entry with the issue number. `keys` are patterns for `<instruction form>:<field>`. `snippets` limits the entry to snippets with those names. `platform` (`arm64` or `x86-64`) limits the entry to hosts with that CPU: on another host the entry is not read, so it hides nothing there and prints no note. `sign_bits_only = true` limits the entry to a mismatch in the XMM registers or in memory where the two sides differ in nothing but sign bits (bit 31 of an XMM lane, bit 7 of a memory byte).
3. Unicorn is wrong: add an `[[oracle_defect]]` entry with the reason. `runs` names runs to skip. `instructions` with `flags` names flags that are not compared after those instructions.

An unknown field, a field of a wrong type and an empty list are errors that name the field. Leave a list out when the entry holds for everything.

When you fix a known issue, remove its `[[known]]` entry in the same change. A default run prints a note for each known entry that did not occur.

### Licence of the cases

`conformance.blood` and `fuzz.blood` are ports of files of sp00nznet/xboxrecomp at commit 37b61d5. Their licence is `x86_oracle/third_party/xboxrecomp/LICENSE`.

## Shader oracle

```
blood run recomp.main -- test shader_oracle
blood run recomp.main -- oracle shaders [OPTIONS]
```

It checks the HLSL that `runtime/gpu/shaders.cpp` generates for NV2A vertex programs and register combiners against the CPU evaluators of sp00nznet/xboxrecomp (`nv2a_vsh_interp.c` and `nv2a_combiner.c`).
Run it before you merge a change in `runtime/gpu/shaders.cpp`.
It runs on Windows only, because it runs the HLSL on WARP, the software driver of Direct3D 11. It needs `clang` and `clang++` on PATH (MSYS2 UCRT64).
The first run builds the host into `out/shader_oracle`.

What it runs:

- The states in `shader_oracle/cases`. Each is a hand-written state that shows one edge.
- The dumped states of the games, when the dumps folder has them (see "Dumped states").
- 400 pixel states and 200 vertex states of the fuzz generators in `tools/blood/core/shader/fuzz.blood` with seed 1.

A state is a text file. A vertex state holds the program words, the 192 constants, the input registers with their formats and the raw bytes of up to 8 vertices. A pixel state holds the fields of `PixelKey` (the combiner registers, the texture modes, the fixed-function words) and the combiner factors.

How it works: `host.cpp` is compiled against `runtime/gpu/shaders.cpp` of this checkout and the two evaluators. For a vertex state it compiles `VertexProgramHlsl`, draws the vertices through the input layout of the dumped formats and reads the outputs back with stream output. For a pixel state it compiles `PixelHlsl`, draws 48 samples (all inputs 0, all 1, all 128/255, then random 8-bit values from the seed) into a float target with 1x1 textures and reads the colours back. The evaluators get the same inputs. The oracle compares the two results.

It keeps each question to the host program and its answer in the folder `answers` of the work folder. `--answers <folder>` judges kept answers on any system. It refuses the answers to other states or another seed. A state file with other spaces is another state, because the host draws its samples from the text of the file.

It compares, with an absolute and relative tolerance of 1e-4: `oPos` (ours taken back from clip space to screen space), `oD0`, `oD1`, the fog value and `oT0` to `oT3` of each vertex, and the colour of each pixel with ours clamped to 0..1.

It does not compare:

- A vertex or pixel for which the reference gives infinity or NaN.
- `oB0`, `oB1` and `oPts`. The reference has them, the host does not read them back.
- The fixed-function vertex pipeline. Only vertex programs are dumped.
- Texture sampling. The test gives each stage one texel and gives the reference the result of each stage: (0,0,0,1) for no texture, the coordinates for pass-through, the texel for a sampling mode. The dot-product and bump modes are not checked.
- Alpha kill, the alpha test, shadow compare, fog blending without a final combiner and the wide and render-target texture flags. The host turns them off.
- A pixel state that is not programmable. It is skipped, and the output says how many.

The output gives the count of vertex instruction forms that ran (102 with the dumps of 2026-12-05, 37 of them in the dumps). A form is the MAC and ILU operation of one instruction, such as `mac mad + ilu rcp`. A green run proves only the forms it ran.

### Dumped states

The dumps are game data. They are not in the repo. The default folder is `~/.local/share/xbe-shader-oracle/dumps` (`--dumps` or `XBE_SHADER_DUMPS` change it). Without dumps the run says `dumped 0 NONE` and checks only the cases and the fuzz states.

To make them:

1. In a worktree of the game repo, apply the capture patch to the SDK and build: `git -C sdk apply <this checkout>/tests/shader_oracle/capture_state.patch`, then `build.bat`. Do not commit the patch there. It makes `CaptureShaders` write a `.state` file beside each shader of a captured frame.
2. Run the walk of the game with frame captures: `blood run recomp.main -- check household` in bustinout-recomp, `blood run recomp.main -- check city --renderer vulkan` in urbz-recomp. The check turns the sound off.
3. Collect: `blood run recomp.main -- oracle shaders --collect <game worktree>/out/check --game bustinout` (or `--game urbz`). The walk of The Urbz keeps only the newest 12 captured frames, so run this command each few seconds while that walk runs. The walk of Bustin' Out keeps all its frames, so run the command once after it. The command copies each new state once, named by its hash.

On 2026-12-05 the two walks gave 609 states of Bustin' Out and 1841 of The Urbz: 2361 vertex programs and 89 pixel states, all 89 programmable.

### Where the reference is not the NV2A

xemu (commit 04ff7fb, `hw/xbox/nv2a/pgraph/glsl/vsh-prog.c`) and the NV_vertex_program1_1 specification decide these. Ours follows them.

- RCC clamps to 2^64. The reference has 1.884467e19, a typing error. `tools/blood/core/shader/reference.blood` corrects the copy that the host is built from. The vendored file stays unchanged.
- A product with a zero is +0 in MUL, MAD, DP3, DPH, DP4 and DST, also for a negative factor or an infinity ("Vertex Program Floating Point Requirements" in the [NV_vertex_program specification](https://registry.khronos.org/OpenGL/extensions/NV/NV_vertex_program.txt)). The reference multiplies with IEEE rules. `reference.blood` corrects this in the same copy.
- A write to `oFog` puts the first lanes of the result into the lanes of the mask. The reference writes lane by lane. The fuzz writes `oFog` only with the mask x, where both agree.
- In an instruction with a MAC and an ILU operation, the MAC cannot write R1. The reference lets it. The fuzz does not make such a write.
- MUX on the low bit of `r0.a` is defined only for an 8-bit `r0.a`. The fuzz uses it only in stage 0.

The fuzz gives a scalar ILU operation a constant operand that is not zero. The edges at zero are in `shader_oracle/cases`.

### Result

`PASS` and exit code 0 mean that every mismatch is in `shader_oracle/known_mismatches.toml`. `FAIL` and exit code 1 mean that a mismatch is new or that a state did not run. For a new mismatch the oracle prints the state file, the inputs and both results. It also finds the place: for a vertex the first instruction after which a register or an output differs, for a pixel the first combiner stage, or the final combiner, or the texture stages.

| Option | Use |
| --- | --- |
| `--only <pattern>` | Run only the states whose name matches the pattern (`case/*`, `dump/urbz/*`, `fuzz/vertex_0039`), and print the known mismatches in full |
| `--seed N`, `--fuzz-pixel N`, `--fuzz-vertex N` | Change the fuzz run |
| `--dumps <folder>` | Read the dumped states from this folder |
| `--collect <folder> --game <name>` | Copy the states of a capture folder into the dumps folder |
| `--show N` | Examples to print for each mismatch (default 2) |
| `--answers <folder>` | Judge the kept answers of this folder, and start no host |
| `--localize N` | States for which the oracle finds the place (default 60). A state past this limit gets the key `not localized` and counts as new |
| `--tolerance X` | Absolute and relative tolerance (default 1e-4) |

### When a mismatch is new

1. Find which side is wrong. xemu and the NV_vertex_program and NV_register_combiners specifications decide. The reference is wrong in some cases.
2. Ours is wrong: fix it, or open an issue and add a `[[known]]` entry with the issue number. `keys` are patterns for the keys that the output prints (`vertex:mac add + ilu rcp to oT0`, `vertex:unwritten oD1.a`, `pixel:stage.rgb.sum`). `states` limits the entry to states with those names. Add a state to `shader_oracle/cases` that shows it without the dumps.
3. The reference is wrong: add a correction to `reference.blood` with the source, or keep the fuzz away from the case and write it down above.

An unknown field, a field of a wrong type and an empty list are errors that name the field. Leave `states` out when the entry holds for every state.

When you fix a known issue, remove its `[[known]]` entry in the same change. A default run prints a note for each known entry that did not occur.

### Vendored files

`shader_oracle/third_party/xboxrecomp` holds unchanged files of sp00nznet/xboxrecomp at commit 37b61d5 with their licence: the register combiner evaluator and the vertex program interpreter (`src/kernel`).

## Stand-in shaders

```
blood run recomp.main -- test stand_in
blood run recomp.main -- oracle stand-in [OPTIONS]
```

It checks that the stand-in shaders of `runtime/gpu/stand_in.cpp` draw the same as the shaders that `runtime/gpu/shaders.cpp` generates for one state.
The Vulkan renderer draws with a stand-in until the pipeline of a draw is built, so a difference is a draw that changes its look once.
Run it before you merge a change in `runtime/gpu/shaders.cpp` or `runtime/gpu/stand_in.cpp`: some drawing rules are written in both files, and this test fails when only one of them changes.
It runs on macOS only, on the GPU of the computer. It needs `clang++` (Command Line Tools) and Homebrew with `brew install glslang molten-vk vulkan-loader`.
The first run downloads the Vulkan headers that `cmake/XbeRecomp.cmake` pins, so it needs `git` and a network connection.
Each run builds the test into `out/stand_in`. It prints the output when the test has ended, and keeps it in `out/stand_in/output.txt`.

What it runs, each group with seed 1:

- `vs oracle cases`: the vertex states in `shader_oracle/cases`.
- `vs formats`, `vs one lane`, `vs transform programs`: each vertex format, `add` and `mad` with one lane read, and programs as the XDK writes them.
- `vs rcc`: `rcc` of zeros, infinities and other numbers of both signs. It compares both shaders with the values of the NV_vertex_program1_1 specification, not only with each other.
- `vs zero products`: `dp3`, `dph`, `dp4` and `dst` with zeros times infinities and negative factors, compared with the values of the NV_vertex_program specification in the same way.
- `vs program fuzz`: three groups of 200 random vertex programs. `wild` adds each vertex format, `a0`, the back colours and missing inputs. `written` writes each temporary register first.
- `vs fixed transform`, `vs fixed quads`, `vs pretransformed`: the fixed-function vertex pipeline with lights and texture coordinate generation.
- `equal`: one shader draws the depth, then the other draws with the depth test EQUAL, in both orders.
- `clamped stages`: which texture stages `ClampedStages` of `runtime/gpu/backend_common.cpp` clamps, for 11 small draws. One has the two layers of the limousine's tub in The Sims: Bustin' Out. It compares with the expected stages, not with the other shader.
- `ps`: random register combiners, texture modes and fixed-function stages, with the alpha test, alpha kill, two sided lighting and screen quads.
- `vs dumped` and `ps dumped`: the dumped states of the games, when the dumps folder has them. It is the folder of the shader oracle (see "Dumped states" there), and `--dumps` or `XBE_SHADER_DUMPS` change it. The dumps are game data and are not in the repo. Without dumps the run says `dumped states 0 NONE`.

How it works: `test.cpp` is compiled with the two files under test and draws each state twice on a Vulkan device. For a vertex state it reads back all outputs of both vertex shaders. For a pixel state both pixel shaders draw 16x16 pixels into a float target. Positions must be equal in each bit. The other outputs may differ by 1e-4, and pixels by 2e-3 in at most 12 channel values of a group, because a filter weight can round the other way.

In the three program fuzz groups the generated shader gives a wrong value in a few states, such as 2 for a `mad` or `add` with a lane that is a constant 0. One state was traced on 2026-12-24: seed 1, `vs program fuzz`, state 93, at the commit "Give a product with a zero +0 in dp3, dph, dp4 and dst". There the Metal source of MoltenVK is right and the compiled shader is wrong: it drops `v10.x` from a `precise` `v10.x + 0`. The fault stays without fast math and without the optimizer of SPIRV-Tools, so it is in the Metal compiler of Apple. The other states were not traced. No program of the two games showed it. So in these groups the vertex program interpreter of sp00nznet/xboxrecomp judges each difference. The fog and the back colours come from the program that `FillStandIn` decoded, run on the CPU in `test.cpp`, so a wrong decode of these outputs is not found here. A state where the stand-in is wrong fails the group, and so does a position that differs by 1e-5 or less, whatever the interpreter says. Up to 4 percent of the states may have a wrong generated shader. The output gives the counts.

With another seed a fuzz group can fail although both files are right, because the shader compiler treats the generated shader in another way than the loop of the stand-in. Of the seeds 1 to 12, two fail on an M2 Pro with MoltenVK 1.4.2, both in `vs program fuzz written`:

- Seed 3, state 148: `rcp` of a result of `exp`. The fast math of Metal computes `1 / exp2(x)` as `exp2(-x)` in the generated shader, also for a `precise` value, and the last bits of the position change. `rcp` and `rcc` of a result of `rcp`, `exp` or `lit`, and `log` of a result of `exp`, can do the same. `MVK_CONFIG_FAST_MATH_ENABLED=0 blood run recomp.main -- oracle stand-in --only "vs program fuzz" --seed 3` passes.
- Seed 12, state 141: `exp` of a number that is known when the shader is compiled. The compiler gives 0.5 for `exp2(-1)`, and the GPU gives 0.49999994. This seed fails without fast math too.

In the 175 captured vertex programs of the two games no position comes from `exp`, `log` or `lit`, and `vs dumped` has no difference. Set `MVK_CONFIG_FAST_MATH_ENABLED=0` only to find the cause of a failure in these three groups: without fast math `vs one lane` and `vs dumped` fail, because the generated shader then gives wrong texture coordinates and colours.

It does not compare:

- Either shader with the NV2A, except in `vs rcc` and `vs zero products`. A rule that is wrong in both files passes. The shader oracle checks that.
- Draws of points, and states for which `FillStandIn` gives no stand-in.
- A fuzz program that computes an infinity or a value past 1e15.
- A pixel state that muxes on the low bit of `r0.a`, where a difference in the last bit picks the other input. The output says how many channel values that were.
- The HLSL that DXC compiles on Windows. The test compiles with glslang, and it changes the generated vertex shaders so that glslang does not fold a comparison of two constant vectors wrongly.
- Blending, and the choice of the stand-in pipeline in `vulkan.cpp`.

### Known differences

Two groups make states where the stand-in is known to give another colour (issue #92). The known difference does not fail the run, and the output says `KNOWN`. Any other difference in these groups is `WRONG`:

- `ps alpha at limit`: the alpha is at the limit of the alpha test. The stand-in adds the bias before the second product, so the alpha can round to the other side. Only a pixel that one shader alone discards is excused.
- `ps fogged coordinates`: the final combiner fades a pass-through texture coordinate into the fog. The stand-in clamps a coordinate over 1 before the fog, the generated shader after it. So only a red, green or blue value that is lower in the stand-in is excused, of any cause.

When you fix one, remove the `KnownDifference` of its group in `main` of `test.cpp` in the same change, so that the group can fail. The output prints a note when a known difference did not occur.

### Result

`PASS` and exit code 0 mean that no group is `WRONG`. `FAIL` and exit code 1 mean that a group is, that a state did not run, that the shader never ran for a vertex, that a group drew nothing, or that the test crashed or ran into the time limit. An output that names a group that compared nothing fails too, whatever the exit code of the test is. The run prints the first differences of each group with both values, and writes the generated shader of those states to `out/stand_in/failures`.

| Option | Use |
| --- | --- |
| `--only <text>` | Run only the groups whose name holds the text |
| `--seed N` | Change the random states |
| `--dumps <folder>` | Read the dumped states from this folder |
| `--show N` | Differences to print for each group (default 3) |
| `--timeout SECONDS` | Stop the test and report `FAIL` after this time, without the build (default 600) |

## Checks of Windows

```
blood run recomp.main -- test windows_visit
```

It runs `check household`, `perf`, `ab` and `firststart` against a made-up game with a real window, and checks that a game with faults fails in the right rows. It also checks that a mode takes no walk after a start that failed, that Ctrl+C before, beside, between and after the games puts the sound back and takes no further walk, that a game comes above a window that stays where it is, that no walk is taken under a window that comes later, that a game under another window is not judged and gives no picture of the screen, and that each mode leaves the mouse and the sound as they were. A file takes the place of the output device. It runs on Windows only.
Each start of a case writes its evidence to a folder of its own, `out/windows_visit/<case>/evidence-<mode>-<number>`. When a case fails, the next run of the test moves its folder to `out/windows_visit/<case>-failed`, where it stays until the case fails again.
Run it before you merge a change in what a check of Windows does with a game. The window lies above all others for some seconds, and the mouse moves to it and back, so do not use the computer during the test. The steps for a display in HDR run only on a computer that has one.

## Sound of the computer

```
blood run recomp.main -- test sound
```

It checks that the checks mute the output device and put its state back: two checks that overlap, a check that crashes, one that is killed, and one that finds a note it cannot read. A file takes the place of the device.
Run it before you merge a change in `tools/blood/host/sound.blood`.

## Windows round

```
blood run recomp.main -- test round
```

It runs `recomp round` over two made-up checkouts, with stand-ins for `blood`, `build.bat` and `ninja`: a round that passes, a step whose second start decided, once well and once too slow, a failed build, an old build that must be cleaned, a round with a mode that a game does not have, and Ctrl+C in a step that has muted the stand-in for the output device. The stand-in for `blood` ends at once on Ctrl+C, as `blood run` does.
Run it before you merge a change in `recomp round`. It runs on Windows only and starts no game.

## Parts of the renderers

```
blood run recomp.main -- test gpu
```

It checks the parts of `runtime/gpu` that work without a GPU: the ranges of a memory block that textures share (`free_ranges.h`), and the list of pipelines that the Direct3D 12 renderer keeps between runs (`pipeline_list.cpp`).
Run it before you merge a change in one of them. It needs `blood` and `clang++` on PATH, and takes about 10 seconds with the build.

What it checks:

- 20000 random takes and returns of ranges give the same places as a map of the block does, and the block is whole again at the end.
- The list comes back from its file in the same order. A file with one changed byte, a shorter file and no file give an empty list.
- The pipelines of the last run come first, and a full list drops the ones that were not needed for the longest time.

It does not make a pipeline or a texture. How long a frame takes with them shows only in a game: `recomp check household` of bustinout-recomp counts the late frames in Direct3D 12.

## Guest memory

```
blood run recomp.main -- test memory
```

It checks how `AllocateVirtual`, `FreeVirtual` and `QueryVirtual` of `runtime/kernel/memory.cpp` free a part of a block, the functions behind `NtAllocateVirtualMemory`, `NtFreeVirtualMemory` and `NtQueryVirtualMemory`.
Run it before you merge a change in `runtime/kernel/memory.cpp`, on macOS and on Windows: each has its own code to give pages back.
It needs `blood` and `clang++` on PATH (MSYS2 UCRT64 on Windows).
A run builds `tests/memory/host.cpp` with `runtime/kernel/memory.cpp` into `out/memory` and takes a few seconds. Off Windows the build has AddressSanitizer, so a write past the page list of a block ends the run.

What it checks:

- A release of the tail, the head or one page in the middle of a block frees only that range. The rest keeps its data and its uncommitted pages, as blocks with their own base and size, and the free range can be allocated again.
- A release or a decommit that ends past the block gets 0xC000001A, also when the end is past 4 GB. The block and the block after it keep their data.
- A release with size 0 frees the whole block. It gets 0xC000009F when the address is not in the first page of the block, and 0xC00000A0 when the memory is free.
- A decommit of a part of a block keeps the range reserved, and the pages are zero after a new commit.
- `mem::Read` copies a block for one second while another thread frees and commits it. Without the memory lock the copy reads a page with no access, which ends the run.

### Result

`PASS` and exit code 0 mean that every check passed. `FAIL` and exit code 1 mean that a check failed, and the test prints each one.

## Texture coordinates

```
blood run recomp.main -- test texcoords
```

It checks `CopiedTexcoords` of `runtime/gpu/vertex_program.h`, which says which texture coordinates a vertex program passes on unchanged.
The renderers read wrap as clamp only for those (`ClampedStages` in `runtime/gpu/backend_common.cpp`): a program that scrolls a texture needs the wrap that the title set.
Each case is a small program in microcode with the register that each stage must report. One of them has the two layers of the limousine's tub in The Sims: Bustin' Out, where the clamp removed the ripples (julian-perge/bustinout-recomp#104).
It does not draw, so it does not check the samplers of a renderer. The group `clamped stages` of the stand-in test checks `ClampedStages`.
It needs `blood` and `clang++` on PATH (MSYS2 UCRT64 on Windows), and takes a few seconds.

## Files

```
blood run recomp.main -- test files
```

It checks what `NtWriteFile` of `runtime/kernel/files.cpp` leaves on the disk while the file is still open: another handle sees every byte of a finished write.
On Linux it also writes to `/dev/full`, where the write itself has to fail with 0xC000007F (disk full). Neither Windows nor macOS has that file, so run the test on Linux too when you change `Transfer`.
Run it before you merge a change in `runtime/kernel/files.cpp`.
It needs `blood` and `clang++` on PATH (MSYS2 UCRT64 on Windows), and takes a few seconds.

## Bridge

```
blood run recomp.main -- test bridge
```

It checks the listener that `XBE_BRIDGE=1` starts in a game (`runtime/bridge`) and its client `recomp bridge`.
Run it before you merge a change to either, on macOS and on Windows: the sockets and the session folder differ between them.
It needs `blood` and `clang++` on PATH (MSYS2 UCRT64 on Windows).
A run builds `tests/bridge/host.cpp` with `runtime/bridge/bridge.cpp` into `out/bridge`, both as C++11, and takes about 15 seconds. Its 16 parts run beside each other, each with hosts and a session folder of its own, because the no-frames caps wait 12 and 10 seconds.

What it checks:

- The session file: one for each host, named `<game>-<pid>.json`, with the fields `game`, `pid`, `port`, `token` (32 hex digits) and `started`, mode 0600 off Windows, and no other file beside it.
- `status` gives the status object of the host.
- `log` gives the lines after `--since`, at most 1000 in a reply, with `next` and `dropped`: on an empty ring, on 5 lines, and on 6101 lines, more than the 4096 that the ring keeps. It gives back lines with quotes, backslashes, control characters and UTF-8 as they were, and each byte that is not part of valid UTF-8 as U+FFFD.
- A wrong token, an unknown command, a sequence that is not a number and a request longer than 4 KiB get an error, and the listener answers after them.
- A client that sends one byte every 0.2 seconds, before the end of its request or after the reply, holds the listener and `bridge::Stop` for less than 3 seconds.
- Two hosts at once get two files and two ports. Without `--pid` the client does not choose between them, and with it the client picks each.
- `bridge::Stop` and a normal exit remove the file and close the port. A killed host leaves its file: the client lists it under `stale` and leaves it in place.
- A host that does not start the bridge writes no file. A host whose session folder cannot be made fails to start and writes no file.
- `read` gives up to 4096 bytes of guest memory in hex. A range outside the guest memory gets `unreadable`, and a size of 0 or over 4096 or an address that is not hex gets the usage.
- `press` without `until` holds the buttons for exactly N frames: the fake game sees them on N frames and released after.
- `press ... until` stops on the first frame the condition holds, and the reply gives that frame count. A condition that is true before the first frame still holds the buttons for one frame and reports `frames` 1. A condition that never holds ends after N frames with `matched` false.
- Each condition type (`u8`, `u16`, `u32`, `i32`, `f32`) and operator, a named value, an unknown named value and an unreadable address give the expected `matched` and `value`. An `f32` condition compares as a float, so `==0.1` matches the float 0.1, and a number outside the range of a float gets an error. Bad buttons, frame counts, conditions and word counts get an error, and the client gives it as JSON for a `--frames` far out of range too.
- A condition address can be a pointer chain. A chain of two reads and one of 8 reads give the expected `value`. A hop that reads 0, an address outside the guest memory or an offset past 0xFFFFFFFF gives `matched` false and `value` null with no error, and a wait goes on until the pointer is set and then matches. A chain of 9 reads and malformed brackets get an error.
- During a press, a second press or wait gets `busy`, and `status`, `read` and `log` answer. All 16 button names reach the pad.
- A client killed during a press releases the pad, and the next press runs.
- A state name resolves through `tools/states.toml`, from `--states` or from a folder below the one that holds `tools`. An unknown name gets an error that lists the known names. A state with `offsets` reads through the chain that they make. A state with a bad type, a state whose `offsets` is not a list and a name with no `tools/states.toml` above the current folder get an error.
- A host with no guest memory (argument `native`) takes named values, and `read` and a condition on an address get the error `no guest memory`.
- A press whose frames stop (the host stops calling `bridge::OnFrame`) ends at its cap of frames / 30 + 10 seconds with the error `no frames` and the frames it held, and the pad is released.
- `frame OUT` writes the next frame of the fake game as a PNG to a path with spaces and non-ASCII characters, and prints the path, the width and the height. The PNG holds the 3 x 2 picture of the fake game, with red, green and blue in their places. A folder that does not exist gets `cannot write`, a missing file name gets the usage of the client, and a word after `frame` gets `usage: frame`.
- During a frame wait, `status`, `read` and `log` answer within 2 seconds, and a second `frame`, a `press` and a `wait` get `busy`. A `frame` during a press gets `busy`.
- A frame wait whose frames stop ends at its cap of 10 seconds with the error `no frames`, and no file is written. When the frames come back, the next `frame` runs.
- A game that quits or is killed during a frame wait makes the client fail within 5 seconds, and no file is written. A client killed during a frame wait frees the listener: the next `frame` runs.
- A `status` beside the session files of 15 games that are gone answers in less than 1 second and lists all 15 as `stale`.
- Answers that the bridge never gives, from a listener of the test: text that is no JSON, a JSON list, no answer, 6 seconds of silence and a picture that does not fit its size each give their error. An answer in three parts is read to its end.
- The library `host/bridge.blood`, which a driver uses without a process for each call: `status`, a press, a wait for frames, a wait for seconds and a picture.

How it works: `host.cpp` starts the bridge with a fixed status (argument `on`, `native` for no guest memory, or `off` to leave it off) and reads commands on its standard input: `add N` adds N log lines, `text HEX` adds one line of these bytes, `stop` calls `bridge::Stop`, `stop on frame` and `stop on press` call it once a client waits for a picture or holds the pad, and the end of the input ends the host.
It also runs a fake guest: 64 KiB of guest memory at 0x10000 (byte i holds i & 0xFF), a thread that calls `bridge::OnFrame` 60 times a second, a pad that the bridge sets, and the named value `a_frames`.
When `bridge::FrameWanted` is true, the same thread gives the bridge a 3 x 2 BGRA picture through `bridge::DeliverFrame`, as the renderers do with the guest's front buffer: pixel i has blue i * 40 + 1, green i * 40 + 2 and red i * 40 + 3.
The memory holds a pointer chain: the u32 at 0x14000 is 0x14100, the u32 at 0x14104 is 0x14200 and the u32 at 0x14208 is 42. The u32 at 0x14010 is 0, the u32 at 0x14020 points outside the memory and the u32 at 0x14030 points to itself.
On each frame that A is held, `a_frames` counts up, and at 7 the fake game sets the byte at 0x12000 to 1.
The commands for the fake guest are `frames on` and `frames off`, `frame us N` (the microseconds between two frames), `reset` (memory, pointer chain, counts and the byte at 0x12000), `poke ADDRESS HEX`, and `seen`, which prints the pad and the number of frames it was held.
With a file as its third argument, the host reads the commands from there and stays when the file ends. For such a file there are also `sleep MS`, `log TEXT`, `exit CODE` and `menu FOLDER`, which moves through the pictures of a made-up menu with the scripted pad and writes them as frame captures.
The test sets `HOME` (`LOCALAPPDATA` on Windows) to a new temporary folder, so the hosts and the client see no session file of a game that runs on this computer.

### Result

`PASS` and exit code 0 mean that every check passed. `FAIL` and exit code 1 mean that a check failed: the script prints each one with what it got.

## Walks

```
blood run recomp.main -- test walk
```

It takes walks of both games through the host of `tests/bridge`, with the start, the stage, the bridge client, the scripted pad and the frame captures that a check uses. It needs `blood` and `clang++` on PATH (MSYS2 UCRT64 on Windows) and takes about 10 seconds. No other test runs beside it, because it measures the time until a dead game is seen.

- The walk of The Urbz to the first room passes at about 2,400 frames per second with a loading screen that stays longer than 600 frames ([#104 of urbz-recomp](https://github.com/julian-perge/urbz-recomp/issues/104)).
- A walk ends in less than 2 seconds with a failure when its game ends, and when its game hangs after a crash.
- A game that ends before its bridge answers is named with its exit code.
- A walk over the number of the values does not begin.
- The walks through the pages, the keyboard and the crowd reach the end of a made-up menu that is one press longer than the walk expects.
- A walk with an unknown button and a limit in frames do not compile.

## macOS apps

```
blood run recomp.main -- test mac_app mac_package mac_packed
```

The three tests run on macOS only and need no game. `mac_app` needs `cmake`, `ninja` and the network for its first build.

- `mac_app` starts the runtime with a stand-in for the window, in an app and outside one. It checks which folders the game writes, which compiler and which Vulkan library it takes, and that an app never falls back to Apple's tools.
- `mac_package` packs a made-up build with `recomp mac app`. It checks the files, modes, links, `Info.plist` and signatures of the app, and each build that is refused. It also checks that `recomp mac compiler` refuses a wrong download.
- `mac_packed` runs `check tools` and `check package` on a made-up build, which `recomp release` packs and checks. The faults are a second PLAY that builds again, an app that writes into itself, a check of the launcher that fails, a package with a file that its list does not name, a release with another MoltenVK, and a game that runs a compiler and loads a MoltenVK outside of its app. `lsof` tells both paths from outside of the sandbox, because `ps` shows only the name that a program was started with. It also changes the app of a finished zip and expects `release check` to refuse its signature.

`compare mac_app` and `compare mac_compiler` hold both commands to the old tools. The source of LLVM has 150 MB, so no case unpacks it.

## Speed, camera and rounds

```
blood run recomp.main -- test speed check_all
```

It builds `recomp` with the values of a made-up game and runs its checks against the program of `tests/speed`. That program answers through the real bridge as both games do: it has their HUD clock, sound clock, vehicle trip, camera, menus and settings panel at the addresses of the games, and it takes the virtual pad. The tests need `blood`, `clang++`, `git` and `ninja` on PATH, run on Linux only, and take about 4 minutes. No other test runs beside them, because they measure rates.

`speed` has the values of The Urbz:

- A whole `check speed` passes at the seven limits and measures the camera at three of them, although the game opens two messages and takes the camera over once.
- The same check ends with 3 beside a program named `ninja`.
- `check camera --pid` writes its numbers with `--out`, passes with `--base` at another limit, and fails for a camera that turns with the frames.

`holds` runs on Windows only. It starts `check camera --pid` beside that program and reads from the log of the program how long DOWN was held in the pause menu: 5 times one second, and no hold may be 50 ms off. `blood run recomp.main -- test holds --case "all holds"` does it 50 times and takes about 4 minutes.

`check_all` has the values of The Sims: Bustin' Out:

- A round goes on after a mode whose game crashes, names that mode, and counts the walks of all modes in one file.
- The next round takes the modes that passed from the ledger, and a walk over the number of the values does not begin.
- A round that gets SIGTERM ends its mode and the game.
