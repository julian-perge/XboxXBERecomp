# Start a recomp of a game

This guide goes from your own disc of an original Xbox game to its first picture in a window of your computer. You build the empty template first, with a stand-in for the game. A fault that you meet after that comes from the game and not from your tools.

No file of a game goes into a repository: no disc image, no `default.xbe`, nothing of `assets` and nothing of `generated`. The `.gitignore` of the template leaves them out.

## 1. Install the tools

You need [Blood](https://github.com/anomalyco/blood) 0.0.30 on every system, because `workspace.blood` pins that version. On macOS and Linux, install it with its own installer:

```
curl -fsSL https://raw.githubusercontent.com/anomalyco/blood/v0.0.30/tools/install/install.sh -o ~/install-blood.sh
sh ~/install-blood.sh --version 0.0.30
export PATH="$HOME/.blood/bin:$PATH"
```

Put the last line into the start file of your shell too. On Windows, run this in PowerShell, and open a new terminal after it:

```
Invoke-WebRequest https://raw.githubusercontent.com/anomalyco/blood/v0.0.30/tools/install/install.ps1 -OutFile $HOME\install-blood.ps1
powershell -ExecutionPolicy Bypass -File $HOME\install-blood.ps1 -Version 0.0.30
```

`blood --version` must print `blood 0.0.30`. The other tools depend on the system:

| System | Tools |
| --- | --- |
| Windows | Visual Studio 2022 with **Desktop development with C++**, **C++ Clang tools for Windows** and **C++ CMake tools for Windows**, and Git for Windows |
| macOS on Apple Silicon | Apple's Command Line Tools (`xcode-select --install`) with Apple Clang 17 or newer, and `brew install cmake ninja vulkan-loader vulkan-headers molten-vk` |
| Linux | `git`, `clang`, `lld`, `cmake` 3.25 or newer, `ninja`, `zstd`, `file`, `binutils`, and the development packages of glslang, SPIRV-Tools, zlib, Vulkan, X11, Wayland and the sound system. [action.yml](../.github/actions/build-game/action.yml) lists the packages for Ubuntu 24.04 |

On Windows, run the commands of this guide in Git Bash, and `build.bat` in a command prompt.

## 2. Make the repository

```
mkdir my-game && cd my-game
git init -b master
git submodule add https://github.com/julian-perge/XboxXBERecomp.git sdk
cp -R sdk/templates/game/. .
cp sdk/package.lock .
blood pkg fetch
```

Run every later command in the folder of your game. `blood run recomp.main -- pins` must end with `VERDICT pass`. It checks that your game builds its tools as the SDK does.

Three files of the template are for programs that you may not use. `AGENTS.md` and `CLAUDE.md` hold the rules for coding agents. [Orca](https://github.com/stablyai/orca), a program that runs such agents, reads `orca.yaml` when it makes a worktree. The build needs none of the three.

## 3. Name the game

Set `PROGRAM`, `TITLE` and `REPO` at the top of `tools/game/values.blood`. `PROGRAM` is the file name of the program without an ending, and `REPO` is the name of your repository on GitHub, such as `somebody/my-game`. Then write the names into each file that repeats them:

```
blood run recomp.main -- facts --write
```

These texts stay for you:

| Where | What to write |
| --- | --- |
| `.short_title` in `src/common/game_info.cpp` | The title in the message boxes |
| `.log` in the same file | The start of the name of the log file |
| `README.md` | Each place with "Game Title" and `Game.exe`. Leave the empty headings below "Features" until you have something to write there |
| `app` in `tools/game/values.blood` | The name of the macOS app, and its identifier, such as `io.github.somebody.my-game`. Only `recomp release pack macos` needs them |
| `env_prefix` in `tools/game/values.blood` | The start of the variables of your game, such as `MYGAME_`. The checks that start the game need it, and `check build` does not |

The package name `game` in `tools/game/package.blood` and the folder name `game` in `CMakeLists.txt` stay as they are. The tools of the SDK look for the package by that name. Commit the result.

## 4. Build with the stand-in

```
blood run recomp.main -- xbe stand-in .
blood run recomp.main -- facts --check
blood run recomp.main -- check build
```

`xbe stand-in` writes a small made-up XBE to `assets/default.xbe`. `check build` builds the program from it on macOS and Linux, and then judges it. On Windows, run `build.bat` before `check build`. The first build takes minutes, because it also compiles the SDK. Both checks must end with `VERDICT pass`.

`check build` also says that the ledger does not hold this pass. That is right here. The ledger keeps a pass only for a commit without changes, and this build has just changed `config/game.toml`. [game-checks.md](game-checks.md#run-it) says what the ledger is for.

`facts --check` compares the XBE with the SHA-1 in `tools/game/values.blood`, which is the one of the stand-in. The stand-in has a function at each address that the config and `src` name. So a hook, a function or a name with another address gives another stand-in, and the check fails. A value without an address, such as `partitions`, does not change it. That is how GitHub judges your repository while it has no game.

The build wrote the names of the stand-in into `config/game.toml`. Put the placeholder back, or the next build does not look for the names of your game:

```
cp sdk/templates/game/config/game.toml config/game.toml
blood run recomp.main -- facts --write
```

## 5. Extract your disc

Use an image of your own disc, either a dump of the whole disc or the game partition alone:

```
blood run recomp.main -- disc info "<your image>.iso"
blood run recomp.main -- disc extract "<your image>.iso" assets --force
blood run recomp.main -- xbe info assets/default.xbe
blood run recomp.main -- xbe verify assets/default.xbe
blood run recomp.main -- xbe kernel assets/default.xbe
```

- `--force` makes `disc extract` replace the stand-in whatever its size is.
- `xbe info` prints the libraries with their XDK build. The SDK needs a folder `xdk/<build>` for it. See [An XDK build that the SDK does not have](#an-xdk-build-that-the-sdk-does-not-have).
- `xbe verify` ends with 1 for a changed XBE. Some tools that make disc images change one byte, so that the game does not check its disc. Use the unchanged file. [faults.md](faults.md#the-game-does-not-accept-its-disc) says what to do when that check fails. A made-up XBE, such as the stand-in, has no signature and fails too.
- `xbe kernel` lists the kernel functions that the runtime does not have. A call of one of them stops the game.

Now give the check the XBE of your game. `facts --check` fails, and its line `facts.xbe` names the SHA-1 of your file:

```
blood run recomp.main -- facts --check
```

In `tools/game/values.blood`, write that SHA-1 into `xbe` in place of `STAND_IN`, and take out `is_stand_in: true` and the constant `STAND_IN`. Run the command again. It must end with `VERDICT pass`. Commit the change.

## 6. Build the game

Run `./build.sh`, or `build.bat` on Windows. Two things happen that the stand-in did not show:

1. `xbe_symbols` finds the functions of the XDK in your XBE and writes `config/game.toml`. It lists each name that it did not find. Such a name has the address 0: the game then runs its own copy of the function, and the runtime stops when it needs the function itself.
2. `xbe_recomp` translates the whole XBE, and the compiler builds it. This takes from some minutes to more than an hour, depending on the computer.

You correct `config/game.toml` by hand from now on. So that no build writes it again, set `CONFIG_RULE="keep"` in `build.sh`. `build.bat` has no such value, because it leaves a config with the table `[symbols]` alone.

Commit both files, and on Windows run `build.bat` again. Then `blood run recomp.main -- check build` must end with `VERDICT pass`. The ledger keeps this pass only when everything was committed before.

## 7. Take the first picture

Start the program without its launcher and without sound, and let it answer `recomp bridge`. This is the command for macOS. On Linux the folder is `linux-release`, and on Windows the program is `out/build/release/<PROGRAM>.exe`:

```
XBE_SKIP_LAUNCHER=1 XBE_MUTE=1 XBE_BRIDGE=1 ./out/build/macos-release/<PROGRAM>
```

Ask the running game from a second terminal:

```
blood run recomp.main -- bridge status
blood run recomp.main -- bridge frame out/first.png
```

`bridge status` prints how many frames the game has drawn. `bridge frame` writes the next picture as a PNG file. Git ignores the folder `out`, because a picture of the game does not belong into the repository. Look at the file: a movie, a logo or the title of the game is the first picture. A black picture at the very start can be right, so take another one after some seconds.

`blood run recomp.main -- bridge press start --frames 8` presses a button.

## 8. When there is no picture

Expect a stop before the first picture. The log says where. It is `<log name>.log` in the folder `logs` beside the program, such as `out/build/macos-release/logs`. That folder is `<logs folder>` in the commands of these documents.

| What the log or the game shows | What to do |
| --- | --- |
| `indirect call to ... has no recompiled function` | The translation missed a function. Run `blood run recomp.main -- config add-misses config/game.toml <logs folder>/icall-misses.txt`, and build again |
| `kernel export ... is not implemented` | The runtime lacks a kernel function. It belongs into `runtime/kernel` of the SDK |
| `guest trap at ...: not in this image`, or a crash in a function of a section such as `D3D` or `DSOUND` | A function of the XDK has the address 0 or a wrong one in `config/game.toml`. [faults.md](faults.md#a-name-of-the-xdk-is-missing-or-wrong) says how to find it |
| No line about an error, and the frames of `bridge status` stand still | A thread waits. [faults.md](faults.md#no-picture-and-no-error) says how to find what it waits for |
| A picture that is wrong or black | Take a frame capture. [diagnostics.md](diagnostics.md#frame-captures) has the switches |

- [faults.md](faults.md) lists faults that games had on this SDK, with their causes.
- [diagnostics.md](diagnostics.md) lists each switch, the log and the bridge.
- [retail-code.md](retail-code.md) says how to read the code of your XBE in Ghidra.

A release build logs only errors and reports. When that is too little, build with `./build.sh macos-debug` or `./build.sh linux-debug`. A debug build starts a new log file for each run.

## 9. Put it on GitHub

`blood run recomp.main -- docs` checks the links of your documents. `blood run recomp.main -- rules` checks the commits of your branch, and needs a branch `master` or `main` on the remote `origin`. Before the first push there is none, so name your first commit: `blood run recomp.main -- rules --base <first commit>`.

Then push `master`. The workflow of the template builds each pull request on Windows and Linux with a stand-in, so GitHub needs no file of your game. There, `facts.xbe` is `not run` from step 5 on, because GitHub has only the stand-in.

## What comes next

- [game-checks.md](game-checks.md) shows how a check starts the game, walks to a scene and judges it.
- The section [Launcher](../README.md#launcher) of the README says how the game adds its settings and its look.
- [tests/README.md](../tests/README.md#a-release-of-a-game) describes `recomp release`, which packs and publishes the game.
- [bustinout-recomp](https://github.com/julian-perge/bustinout-recomp) and [urbz-recomp](https://github.com/julian-perge/urbz-recomp) are two games that are built this way.

## An XDK build that the SDK does not have

`xdk/<build>` holds two files for one build of the XDK. `layout.toml` has the offsets of its structures, and a game does not build without it. `signatures.toml` finds the functions. When only the signatures are missing, `xbe_symbols` takes those of the nearest build and says so.

1. Copy the `layout.toml` of the nearest build into `sdk/xdk/<build>`, the folder of your build. `config/game.toml` already names your build in `xdk`.
2. Compare each offset with the code of your XBE in Ghidra, and correct it. [retail-code.md](retail-code.md) has the steps.
3. When the names in your `config/game.toml` are complete, make signatures for the next game of this build. `xbe_symbols` is in the build folder:

```
xbe_symbols --sign config/game.toml --out sdk/xdk/<build>/signatures.toml
```

Signatures are lengths and hashes of functions, and hold no code of the library.
