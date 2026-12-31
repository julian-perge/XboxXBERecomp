# Xbox XBE Recomp

A tool for creating unofficial native PC ports of original Xbox games. Games are statically recompiled from their x86 XBE into native 64 bit Windows executables. The game's x86 code is translated to C++ ahead of time. The Xbox kernel and the XDK libraries (Direct3D 8, DirectSound, XAPI, XNet) are implemented at the API level on Windows. Everything is drawn with a native Direct3D 12, Direct3D 11 or Vulkan renderer and played through XAudio2.

For Xbox 360 games, see [Xbox 360 XEX Recomp](https://github.com/TGP482/Xbox360XEX-Recomp).

This tool was originally created for porting [Tom Clancy's Splinter Cell: Double Agent](https://github.com/TGP482/SCDoubleAgent-XBERecomp) and was later used to port:
- [BLACK](https://github.com/TGP482/BLACK-XBERecomp)
- [007: From Russia With Love](https://github.com/TGP482/007FRWL-XBERecomp)
- [007: Nightfire](https://github.com/TGP482/007Nightfire-XBERecomp)
- [Red Dead Revolver](https://github.com/TGP482/RDR-XBERecomp)

> [!NOTE]
> This project does not include any game assets. You must provide the files from your own legally acquired copy of the game to install or build.

## Installation

- Put this repository in your game repository as `sdk/`. This can be a copy or a submodule.
- In the game's `CMakeLists.txt`:
   ```cmake
   include(sdk/cmake/XbeRecomp.cmake)
   file(GLOB XBE_HOST_SOURCES CONFIGURE_DEPENDS src/*/*.cpp)
   list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/game/")
   add_xbe_image(MyGame default.xbe game.toml 128 game)
   ```
- Build with Clang and Ninja (`clang++`, `-fuse-ld=lld`). Zydis, toml++, Dear ImGui, SDL3, RmlUi and FreeType are fetched by CMake. The launcher's stb headers and Barlow fonts are downloaded with their SHA-256 pinned.

## Game Setup

Follow [docs/new-game.md](docs/new-game.md) to start a game: it goes from your own disc to the first picture, and names each command. The other documents say how to [look into a running game](docs/diagnostics.md), [find the cause of a fault](docs/faults.md), [read the code of an XBE](docs/retail-code.md) and [check a game without a person](docs/game-checks.md). Coding agents find the same documents through the skill `xbox-recomp` in `.agents/skills`, which `.claude/skills` links to.

What the parts of a game repository do:

1. `templates/game` is the start of a new repository, with this SDK as the submodule `sdk`. Its workflow builds each pull request on Windows and Linux with a stand-in for the XBE, so GitHub needs no file of the game. `tools/game/values.blood` holds the names of the game, and `blood run recomp.main -- facts --write` writes them into each file that repeats them. `blood run recomp.main -- release pack` packs a build. The two build scripts only call `build.bat` and `build.sh` of the SDK, which expect the XBE as `assets/default.xbe`. A game that commits its `config/game.toml` sets `CONFIG_RULE` in `build.sh` to `keep`, so that a build never writes that file again.
2. `assets` holds the game's XBE and its data folders. No game files, keys or generated code belong in any repository.
3. `xbe_symbols` writes the config. `build.bat` and `build.sh` run it on the first build:
   ```
   xbe_symbols assets\default.xbe sdk\xdk --library MyGame.dll --out config\game.toml
   ```
   This prints the XBE's library versions, picks `xdk/<build>/signatures.toml` and finds the XDK functions and data the host replaces, then writes the config: `[xbe]` with a partition count and the code sections, the `layout.toml` include, `[symbols]` and `[data]`. Misses and ambiguous names are listed and left at 0. The runtime traps when it needs one of them, and the game runs its own copy when it calls one. When no `signatures.toml` exists for the XBE's build, it takes the one of the nearest build and says so. That fills in most names. The build of the game still needs its own `xdk/<build>/layout.toml`.
4. `app::kGame` in `src/common/game_info.cpp` says what the runtime must know about the game: title, window name, log and settings file names, splash, the xbe to exe table, game options, and the hooks for loading, the window, drawing and the pads.
5. Game hooks go in `src/game`. Define `X86_FUNC(sub_XXXXXXXX)` to replace a recompiled function, and call `__imp__sub_XXXXXXXX` to reach the original. `blood run recomp.main -- xbe to-pe config/game.toml game.exe` writes a flat PE with the recompiled functions as exports for Ghidra. A run that stops at an indirect call to code without a function writes `icall-misses.txt` beside its log, and `blood run recomp.main -- config add-misses config/game.toml <that file>` adds the functions to `[functions]` of the config.
6. `build.bat` builds with the clang of Visual Studio. When Visual Studio has none, it takes the first `clang++` on PATH that builds for `x86_64-pc-windows-msvc`, and passes over the one of MSYS2. It names the compiler with its version and path, and stops when that is older than the C++ library of Visual Studio wants. `build.sh` takes the `clang++` on PATH and names it in the same way. Both note the compiler in `built_with.txt` of the build folder. When the compiler, its version or its path is another one, or when the folder has no such note, every object is built again. The downloaded libraries, the settings and the saves in the folder stay. After a build that succeeded, the note also names the commit of the game and of the SDK, and says whether a checkout had changes that no commit held. It names no commit when a checkout changed while the build ran, or without Git. A new commit alone builds nothing again. One game repo can build several images, one config and `add_xbe_image` each; `--name` sets the config's `generated/<name>`, which is the folder argument of `add_xbe_image`. `build.bat` asks its questions only when its input is a console and `CI` is not set, and takes no answer within 10 minutes as a no.

### Windows release from Linux

A game repository can build its Windows release on Linux. It needs a toolchain file for clang, lld-link and an [xwin](https://github.com/Jake-Shadle/xwin) sysroot, such as [the one of bustinout-recomp](https://github.com/julian-perge/bustinout-recomp/blob/master/cmake/windows-cross.cmake). `cmake/XbeWindowsCross.cmake` then gets what a Windows host has and a Linux host does not:

- It builds `xbe_recomp` a second time for the host and runs that one on the XBE. `xbe_recomp.exe` is still built for the compiler folder.
- It makes `code.lib` with `llvm-lib`.
- It downloads `clang.exe` and `lld-link.exe` for the compiler folder from LLVM's Windows release. The version and the SHA-256 are pinned in the file. The host needs `zstd` and `tar` to unpack it.
- It downloads `msvcp140.dll`, `vcruntime140.dll` and `vcruntime140_1.dll` from the package of the Visual Studio installer that holds them, with the address and the SHA-256 pinned in the file. It puts them beside the executables and in the compiler folder, where `xbe_recomp.exe` needs its own copies.

`tools/windows-cross/Containerfile` is a Linux image with every tool this build needs.

### Windows with MinGW

A game repository can also build for Windows with MinGW in MSYS2's UCRT64 shell, with nothing from Visual Studio. Install the tools with `pacman -S --needed git mingw-w64-ucrt-x86_64-{clang,lld,llvm-tools,cmake,ninja}` and configure with the `clang` and `clang++` of UCRT64. `add_xbe_image` and `cmake/XbeMinGW.cmake` then do what differs from a build for the Microsoft ABI:

- `llvm-dlltool` makes `code.lib`. The executable delay loads `<exe>.dll` with `--delayload` and MinGW's `libdelayimp.a`.
- The executables link MinGW's C++ runtime statically, so they load no DLL of MSYS2. The release needs no Visual C++ runtime DLLs.
- The compiler folder holds the `clang.exe` and `ld.lld.exe` of UCRT64 and the DLLs of MSYS2 that they load, about 220 MB. The first start compiles for `x86_64-w64-windows-gnu`.
- The game code DLL links without a C runtime, so the executable applies the DLL's runtime pseudo relocations after it loads it (`runtime/cpu/dispatch.cpp`). A catch clause of the recompiled code needs one, for the vtable of `type_info`.

### macOS and Linux

`add_xbe_image` makes the same two parts on macOS and Linux as on Windows: the executable, and the recompiled code as `<exe>.dylib` or `<exe>.so` beside it. A release leaves the library out. The executable builds it on the first start from the player's XBE (`runtime/app/game_code_sdl.cpp`) behind an SDL progress window. It keeps the finished objects when the build is stopped, and the next start carries on. A newer release that is unpacked over the game builds again what it changed.

- The executable and the library share no symbol names, so a release executable holds no `sub_` symbol. `cmake/XbeBinding.cmake` reads the executable's objects with `nm` and writes the two ends of `runtime/cpu/x86_binding.h`: the overrides and hooks that the executable gives the library, and the recompiled functions that the executable calls.
- Linux: the compiler folder holds `clang` and `ld.lld` from LLVM's Linux release. `cmake/XbeLinuxCompiler.cmake` downloads it with the version and the SHA-256 pinned, and the host needs `zstd` and `tar` to unpack it. Every build folder of a user shares one copy in `~/.cache/xbe-recomp` (`$XDG_CACHE_HOME/xbe-recomp` when that is set). `-DXBE_LLVM_LINUX_DIR=<folder>` uses a `clang` and an `ld.lld` that are already on the machine.
- macOS: the compiler folder holds no compiler. The first start uses Apple's Command Line Tools, and asks macOS to install them (`xcode-select --install`) when they are missing. glslang and SPIRV-Tools are built from source and linked statically, so the executable loads no library from Homebrew. The Vulkan loader and MoltenVK still come from Homebrew at run time.
- macOS, in an app: a program in `X.app/Contents/MacOS` uses no file of Apple's tools or Homebrew. It takes its compiler folder from `Contents/Resources/compiler`, which then also holds `clang`, `ld64.lld` and the stub `libSystem.tbd`, and MoltenVK from `Contents/Frameworks/libMoltenVK.dylib`. It writes nothing into the app, because that breaks the signature. Without `--data` and `RECOMPLAUNCHER_DATA` its data folder is `~/Library/Application Support/<file name of the program>`. `recomp mac compiler` builds that clang and linker from LLVM's source, and `recomp mac app` makes the app from a build folder of a game (`tools/macos/build_compiler.py` and `package_app.py` do the same until no game calls them). The compiler needs Apple's Command Line Tools, `cmake`, `ninja`, 4 GB of free disk space and about 10 minutes, once for each version of LLVM. It stays in `~/.cache/xbe-recomp` (`$XDG_CACHE_HOME/xbe-recomp` when that is set), and `CMAKE_BUILD_PARALLEL_LEVEL` limits its jobs. The app needs MoltenVK 1.4.2 of Homebrew. No app is made when the compiler folder has a file too few or too many, or when a program in it needs a newer macOS than 12 or a library that macOS does not have.
- macOS: the game's `CMakeLists.txt` sets `CMAKE_OSX_DEPLOYMENT_TARGET` before `project()`. The build needs CMake 3.28.
- A cross build (`CMAKE_CROSSCOMPILING`) runs an `xbe_recomp` that is built for the host (`cmake/XbeHostTools.cmake`), as the Windows cross build does.

A new XDK build needs `xdk/<build>/layout.toml` and signatures made from titles whose configs are complete: `xbe_symbols --sign <game>/config/game.toml [<game>/config/game.toml] --out sdk/xdk/<build>/signatures.toml`. Signatures are lengths and hashes of the functions with addresses masked, never library code.

### Tools

The tools move from Python and shell to one [Blood](https://github.com/anomalyco/blood) program, `recomp`, whose source is `tools/blood`. Install Blood 0.0.28, which `workspace.blood` pins, and start it in the folder of the SDK:

```
blood run recomp.main -- --help
blood run recomp.main -- xbe stand-in ..
blood run recomp.main -- disc extract <image> assets
```

The second line writes `assets/<xbe>` of the game folder `..` as a stand-in, so that the game builds without the game. It never replaces a file that it did not write. The executable that comes out plays no other XBE. The third line writes the files of an Xbox disc image into `assets`. `disc info` and `disc list` show what is in the image.

Three commands read the XBE of a game. Start them in the game folder:

```
blood run recomp.main -- xbe info assets/default.xbe
blood run recomp.main -- xbe kernel assets/default.xbe
blood run recomp.main -- xbe verify assets/default.xbe
```

`info` prints the header, the certificate, the sections, the libraries and the kernel imports, and writes them with `--json` or `--markdown`. `kernel` prints which of the imports the runtime of the SDK implements. `verify` checks the digest of each section and the signature of the header by Microsoft, and ends with 1 when one is wrong. Each ends with 1 for a file that is no whole XBE, and with 2 for a wrong command line.

Two more commands take the config of the image, and find the XBE and the recompiled code where it says:

```
blood run recomp.main -- xbe to-pe config/game.toml game.exe
blood run recomp.main -- config add-misses config/game.toml out/build/release/logs/icall-misses.txt
```

`xbe to-pe` writes the image at its addresses as a flat PE, with the recompiled functions and the names of the config as exports. `config add-misses` adds each target of the list that is in a code section to `[functions]`, and keeps the comments of the config. A second run adds nothing and ends with 0. Rebuild after it. Both end with 1 for a file that they cannot use, and with 2 for a wrong command line.

A command that judges ends with a `VERDICT` line and one of these exit codes: 0 passed, 1 failed, 2 wrong command line, 3 could not be judged, 4 nothing ran.

The checks of the games keep these things in one folder for each user of a computer: `~/Library/Application Support/recomp` on macOS, `%LOCALAPPDATA%\recomp` on Windows, and `~/.local/state/recomp` on Linux (`$XDG_STATE_HOME/recomp` when that is set).

- `passes.jsonl` is the ledger of passes, with one line for each pass. A mode that has passed on this commit and computer does not start the game again. It prints the verdict from the ledger with its date and ends with 0. `--again "<reason>"` runs it anyway, and the reason goes into the ledger. A pass counts only for a program that `build.sh` or `build.bat` built from a commit without changes, with the same compiler. The build writes the SHA-256 of the program and of its library into `built_with.txt`, and a pass counts only while both files still have these bytes. A run that fails or cannot be judged after a pass adds a line that withdraws the pass, so the next start runs the mode. A commit that changes only documents keeps the passes of the commit before it. A damaged line stops the check, which names the file and the line to remove.
- `turn` is the lock that lets one check run at a time, and `turn.json` names its owner. A check that waits for it says so at the start and once a minute on stderr, with the game, the mode, the folder and the time of the owner. The lock is free as soon as its owner ends, also when it was killed. A game that a killed check left must be closed first, and the next check names its pid. The owner passes its id in `RECOMP_TURN` to the modes that it starts, so they run in its turn. Each of them holds the lock `steps`, and the next owner waits for it, so a mode whose owner was killed still ends before the next check begins. A measured run looks once a second for a compiler or another game. One that starts and ends between two looks stays unseen.
- `shadercache/<game>` holds the compiled shaders that all checks of a game share. The stage of a check links to it, so a new checkout and a clean build start with the shaders of the runs before them. The first check copies what the folder of its build has. Each file is named by its shader source and its compiler, and the Vulkan pipeline file names its device and driver, so the game compiles again what another version made and skips a damaged file. A game whose values say `shader_cache: .Cold` starts without it, and gets no second start, because that one would be as cold. To start cold once, delete the folder. It must be a real folder: a check refuses a link there.
- `cold-failures.jsonl` has one line for each failed start that compiled shaders, with its longest frame. The check prints it beside the one before it, so a stop that grows is seen.
- `sound.json` stands there on Windows while a check has muted the output device. It names the checks that did so and the state before them. The last check to end puts that state back. After a killed check, the next one does. Set `RECOMP_SOUND_DEVICE` to a file to use that file in place of the device.

A start that compiles shaders is slow for that reason, so its times say nothing about the next start. Late frames, waits for a pipeline, the rates of `speed`, the time until a picture comes, and the shaders and medians of a measurement can wait for a warm start (`Judge.is_slowed_by_a_compile` in `tools/blood/values/check.blood`). Such a row waits only when it would hold without the frames and the seconds in which the game compiled shaders. A missing line or counter never waits. When nothing else keeps the mode from passing, the mode starts once more by itself, and otherwise it fails at once.

The second start decides the rows that waited. Every other row must hold in it too: a failure, a crash, a compiler beside it or a missing start is the result of the mode. It must also compile fewer shaders than the first start. If it compiles as many, the cache does not work, and the mode fails and says so. The verdict line names the shaders, the longest frame of the cold start and the rows that the second start decided. Its walks do not count towards the limit of a round. `--replay` judges both starts, and takes a second record only from the same run.

### Windows measurement round

`recomp round` runs one measurement round of the two game repositories on a Windows PC, and prints the time and the verdict of each step:

```
blood run recomp.main -- round --bustinout ../bustinout-recomp --urbz ../urbz-recomp
```

It asks each game for its modes with `recomp check --list`. When a step names a mode that the game lacks, or an `--only` names no step, it ends with 2 before it builds. Then it takes the turn of the computer for the whole round and builds both games at the same time with `build.bat`, after `ninja -t clean`. `--full-clean` deletes `out/build/release` first, as a release check needs. Each step is `recomp check <mode>` in the checkout of its game, so it uses the values and the pinned SDK of that game. `--urbz-city` adds the two steps of the city, which the measurements of The Urbz walk to anyway. `--plan` prints the steps and starts nothing.

A step passes only when it ends with 0 and prints a verdict that passes. After a failed build no step starts, and without the saved game of `household` no measurement of Bustin' Out does. The round starts no step twice. A step that was only slow because it compiled shaders starts once more by itself, and the round takes the verdict of both starts and names the step. The out folder (`out/round/<time>`, or `--out`) holds the output and the record of each step, and `round.md` with the times and with the medians beside the round at `f6f205a`.

`--replay <folder>` judges the kept output of a round that `tools/windows_round.py` ran. A step that passed only at its second try is a failure there.

`tools/windows_round.py` is the old command for the same round:

```
uv run tools/windows_round.py --bustinout ../bustinout-recomp --urbz ../urbz-recomp
```

It takes `~/tmp/timing.lock` once. Then it builds both games at the same time after `ninja -t clean`, which keeps the configure step (`--full-clean` deletes the build folder, as a release check needs). It runs the checks of `<game>/tools/check_windows.sh` in each game and the 8 measurements of [#40](https://github.com/julian-perge/XboxXBERecomp/issues/40) with `--windows 2`. The Urbz pauses its rooftop, so one start of the game measures with the frame cap and vsync, then turns them off with `--then-uncapped` and measures again. The first message of the Bustin' Out household closes during such a second pass, so Bustin' Out starts the game again for the uncapped measurement. The Urbz `ab` runs walk to the rooftop and print the PASS lines of `city`, so the round runs `city` only with `--urbz-city`. A failed step runs once more (`--retries N`), and the output of each attempt stays in the out folder. A failed build stops the round, and the Bustin' Out `ab` runs do not start when the `household` step, which makes their save, failed. `--only STEP` runs only the steps whose name starts with STEP. `round.md` in the out folder holds the time of each step, also when the round stops early, and the medians of the `ab` runs beside the round at `f6f205a`. The exit code is 0 when each step passed.

## Launcher

The launcher opens before the game. The player sets the game up there: a preset or each setting, and the game disc. PLAY writes `settings.toml` and starts the game. On the first start PLAY builds the game code first, and the launcher shows the progress. The F1 panel in the game stays for changes while the game runs.

- **Settings registry.** `runtime/app/setting_list.h` lists every setting once: its key in `settings.toml`, its page, group, label and help, its kind (on/off, a choice, a number, a size, text or a path) and the variable it is bound to. `app::Load` and `app::Save` read and write the file through it, and the launcher makes its pages from it. A setting that cannot change on this system shows the reason and is locked.
- **Presets.** Recommended, Original Xbox and Steam Deck set many settings at once. The home page shows "Custom" when no preset matches. The first start, with no `settings.toml`, applies Recommended, or Steam Deck on a Steam Deck. A Mac has no Steam Deck preset.
- **Game disc.** The home page shows the chosen disc with its title and its picture from the XBE. The disc page lists the discs found beside the game, opens the system's file and folder dialogs, and has a folder browser for a controller. A disc can also be dropped on the window. PLAY is off when no disc is chosen or the disc cannot run, and says why. A disc of another release asks before it starts.
- **One focus.** Keyboard, mouse and controller move the same focus. The bar at the bottom shows the buttons of the device used last, with the labels of the controller type.
- **Skip the launcher.** The `skip_launcher` setting starts the game at once. Hold Shift, or Back on a controller, at the start to see the launcher anyway.

A game turns the launcher on with `GameInfo::launcher`, a `app::Launcher`:

- `settings(SettingList&)` adds the game's settings and presets (`app::Toggle`, `app::Number`, `app::Choice` and `SettingList::Add`), adds values to the SDK's presets with `AddPreset` of the same name, and hides SDK settings with `Hide`.
- `picture(name, disc, out)` makes the picture that the skin names `disc:<name>`, from the files of the player's disc. The SDK's own `disc:title_image` is the XBE's title image. A picture that the disc does not have is drawn as nothing, and the log names it.
- The files of the game's `launcher` folder go into the executable. `skin.rcss` is read after the SDK's style sheet (`runtime/launcher/skin`), so it can change any rule. Pictures and fonts (`.ttf`, `.otf`) in the folder can be used from it. A `launcher` folder beside the executable takes the place of both while a skin is made.
- `disc.rcss` in that folder holds the rules that need the player's disc, such as a rule with a `disc:<name>` picture. The launcher reads it after `skin.rcss`, and only while a disc that can start is chosen. With no disc the launcher keeps the look of `skin.rcss`.
- `style(disc, rcss)` gets the text of `disc.rcss`, or empty text when the skin has no such file, and can change it before the launcher reads it. A game uses it to put in what it reads from the disc, such as colours measured from a picture. When it returns false the launcher uses no disc rules. The launcher calls it each time a disc that can start is chosen, and waits for it, so it must be quick.

`--launcher` opens the launcher in a game that has it off. `XBE_SKIP_LAUNCHER=1` skips it and starts the game as soon as a game-code build is ready. When such a start cannot go on, it logs the reason and exits with code 1 instead of showing it in a dialog. Only the question whether to start another release of the game still waits for an answer.

The launcher has a test mode: `--launcher-script <file>` (or `XBE_LAUNCHER_SCRIPT`) runs one command a line and attaches an SDL virtual controller. The commands are `key <SDL key name>`, `pad <SDL gamepad button name>`, `mouse <x> <y>`, `click <x> <y>` or `click #<id or action>`, `wheel <steps>`, `wait <ms>`, `shot <name>`, `expect <query> <value>`, `disc <path>` (or `none`), `log <text>` and `quit`. Points are in the 1280 by 720 layout. The queries are `page`, `focus`, `preset`, `play`, `play-why`, `disc`, `disc-state`, `dialog`, `build`, `device`, `setting:<key>`, `style` (`disc` while the rules of `disc.rcss` are in use, else `none`) and `picture:<name>` (the size of the picture `disc:<name>`, such as `256x256`, or `none`). Each `expect` logs a PASS or FAIL line. Shots are PNG files beside the script, or in `XBE_LAUNCHER_SHOTS`.

## Features

### Recompiler
- **Function Discovery** - Finds every function in the XBE by following direct calls, code pointers and the gaps between known functions.
- **Jump Tables** - Resolves switch tables of every form the Xbox compiler writes, including byte indexed and backwards tables, memcpy tables and copy sleds.
- **C++ Exceptions** - Supports C++ exceptions, with try and catch blocks working as on the Xbox.
- **x87, SSE and MMX** - Translates x87, SSE and MMX instructions, with the x87 register stack tracked at run time.
- **Overridable Functions** - Makes every recompiled function replaceable, allowing a game to override any of them without editing generated code.
- **Instruction Hooks** - Adds `[[hook]]`, which calls a game function before or after any instruction, and can return from or jump within the function.
- **Analysis Overrides** - Adds `[[function]]`, `[[switch]]` and `[xbe] data_ranges` to add functions, set switch targets and mark data the analysis gets wrong.
- **Incremental Builds** - Only rewrites generated files when their content changes, keeping rebuilds fast.
- **Game Code on the Player's PC** - Builds the recompiled code into `<exe>.dll` on the first start of a release, from the player's own XBE, with the bundled recompiler, Clang and LLD behind a progress window. A release ships no game code. On Linux the library is `<exe>.so`. On macOS it is `<exe>.dylib`, built with Apple's Command Line Tools.
- **XDK Signatures** - Finds the XDK functions and data in a new game automatically and writes its config.
- **LTCG Libraries** - Supports games built with link time code generation, where library functions take their arguments in registers.

### CPU and Kernel
- **Guest Calls** - Adds indirect calls and host calls into game code, with the Xbox's 733 MHz timer and Pentium III CPUID.
- **x87 Precision** - Follows the game's x87 precision setting, giving the same results as on the Xbox.
- **CRT Math** - Computes the game's math functions on the host, fixing math that returned invalid results at random.
- **Kernel** - Implements threads, waits, files, memory, crypto and EEPROM settings, with game files read from host folders or a disc image.
- **Image Switching** - Relaunches into the matching executable when the game loads another XBE, keeping the window on screen without a gap.

### Graphics
- **Direct3D 8** - Implements Direct3D 8 as the XDK does it, including immediate mode draws, palettes, gamma ramps and Direct3D code built into the game.
- **Native Direct3D 12, Direct3D 11 and Vulkan Renderers** - Translates the Xbox's vertex programs, pixel combiners and fixed function pipeline to HLSL, with rendering on its own thread. The `renderer` setting picks one and switches it while the game runs. By default it is the best one for the PC, and one that fails falls back to the others.
- **Picture Shape** - The `aspect_ratio` setting (`auto`, `4:3`, `16:9`, `16:10`, `21:9`, `32:9`) gives the shape the picture is made for, and `auto` takes the shape of the window. The picture is shown at 16:9, or at 4:3 for a 4:3 setting, with black bars where the window has another shape. A game that hooks its projection to `app::HostAspect()` and sets `GameInfo::hor_plus` draws a wider view on a display wider than 16:9, unless the `ultrawide` setting is off. `app::TargetAspect()` and `app::AspectWiden()` give the shape of the shown picture and its growth over 16:9.
- **HDR Output** - The `hdr` setting (`off`, `auto`, `on`) makes the Direct3D 12 renderer present in HDR10 on Windows, with `hdr_paper_white` as the brightness of white in nits and `hdr_peak` as the brightest value, where 0 takes the display's own. `auto` turns it on when Windows runs the display in HDR. `app::Hdr()` tells whether HDR is on and why not.
- **Renderer Extensions** - Allows a game to change render targets, add passes and add to the generated shaders through `gpu::Extension`, set with `gpu::SetExtension` from `GameInfo::init`.

### Audio
- **DirectSound** - Mixes sound in software through XAudio2, with Xbox ADPCM, streams, mix bins and the effects image.
- **Audio Output** - Plays in 5.1 surround, stereo or mono on Windows, and in stereo or mono on Linux and macOS.

### Input
- **Controller** - Supports Xbox, PlayStation and Switch controllers through SDL3, with hot plugging and rumble.

### General
- **Disc Images** - Runs the game from an ISO in the `assets` folder, either a whole disc dump or the game partition, or from the extracted data files.
- **System Link** - System Link can be played over LAN, or by directly connecting to a friend's IP address.
- **Bink Movies** - Fixes Bink movies playing too fast above 30 FPS and crashing on fast reads, for games that use Bink.
- **Crash Dumps** - Writes crash dumps to a `CrashDumps` folder beside the exe.
- **Shader Cache** - The Vulkan and Direct3D 12 renderers keep their compiled shaders in a `shadercache` folder beside the exe, each in a folder of its own, so the next start compiles none of them again. The Vulkan renderer keeps its pipeline cache there too, and the Direct3D 12 renderer a list of the pipelines it drew with. The next start makes those on threads before the title needs them. `XBE_NO_SHADER_CACHE=1` turns all of this off.

### Miscellaneous
- **Boot Splash** - Place a `splash.png` (or `.bmp`) beside the exe to display a splash screen at launch.
- **Diagnostics** - Logs frame timing with `XBE_PERF`, and with it a line `perf: late frame N: guest G ms, present P ms` for each frame whose guest work and present take more than 1.5 frames of the frame cap (25 ms with no cap), so a check can count late frames. It captures a frame with F3 when `XBE_CAPTURE_DIR` is set and enables the Direct3D 12 debug layer with `XBE_D3D12_DEBUG`. For test runs, `XBE_MUTE=1` turns the sound off and `XBE_CAPTURE_EVERY=N` captures every Nth frame, until the capture folder holds a file named `pause`. With `XBE_CAPTURE_PRESENT=1` each capture of the Vulkan renderer also holds `present.bmp`, the picture as the window gets it, with the bars and the F1 panel. When the window is HDR10, the file holds the same picture in SDR. `XBE_NO_STATE_DIRTY` and `XBE_NO_DRAW_REUSE` each turn one speed-up off to measure it. With `XBE_PERF`, a file named `no_state_dirty` or `no_draw_reuse` in the capture folder does the same while the game runs, so one run measures both ways on the same frames. A file named `uncapped` there turns the frame cap and vsync off for as long as it is there, so the same run also measures without them. `XBE_STATE_VERIFY` logs a draw state write that the first speed-up would miss.

## Credits

- [TGP482/XboxXBERecomp](https://github.com/TGP482/XboxXBERecomp) is the origin of this SDK: the recompiler, the runtime, the Xbox kernel and XDK libraries, and the Direct3D 12, Direct3D 11 and Vulkan renderers.
- [abilliontokens/XboxXBERecomp](https://github.com/abilliontokens/XboxXBERecomp) is the fork of it that this one started from.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) for the overridable function layout and instruction hooks this follows.
- [Zydis](https://github.com/zyantific/zydis) for decoding x86 instructions, [toml++](https://github.com/marzer/tomlplusplus) for the configs, [Dear ImGui](https://github.com/ocornut/imgui) for the settings overlay and [SDL](https://github.com/libsdl-org/SDL) for the window, input and controllers.
- [xemu](https://github.com/xemu-project/xemu) and [Cxbx-Reloaded](https://github.com/Cxbx-Reloaded/Cxbx-Reloaded) as references for the Xbox's hardware and API behaviour. This project does not use emulation or any emulator code.
