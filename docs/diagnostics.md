# Look into a running game

This page lists what a game on this SDK tells you about itself: its log, its switches, its frame captures and its bridge. None of it needs a debugger.

## The log

The log is `logs/<log name>.log` in the data folder. Every line also goes to stderr. `.log` in `src/common/game_info.cpp` sets the log name.

The data folder is the folder of the program, unless the option `--data` or the variable `RECOMPLAUNCHER_DATA` names another one. A macOS app writes to `~/Library/Application Support/<file name of the program>`. A relative path in a switch below starts there, and not in the folder of your terminal.

A release build writes only errors and reports. A debug build (`./build.sh macos-debug`, `./build.sh linux-debug`) writes everything, and makes a new file `<log name>_<number>.log` for each run.

F4 writes the audio queue depth in milliseconds and the output shortfall count to the local log. XAudio2 counts a queue that goes dry after filling. SDL counts a refill that falls short or fails. The report contains queue metadata.

A game that does not start ends with one of these exit codes:

| Exit code | Meaning |
| --- | --- |
| 20 | no disc and no `default.xbe` in `assets` |
| 21 | the XBE is another one than the program was built from |
| 22 | the library with the game code is missing, and it cannot be built |
| 23 | no graphics |

## Switches

Set them as environment variables. A game reads each one once, at its start.

| Variable | Effect |
| --- | --- |
| `XBE_SKIP_LAUNCHER=1` | Starts the game without its launcher. When the start cannot go on, the game logs the reason and ends |
| `XBE_MUTE=1` | No sound |
| `XBE_BRIDGE=1` | The game answers `recomp bridge` |
| `XBE_CAPTURE_DIR=<folder>` | F3 saves a frame capture into a new folder there |
| `XBE_CAPTURE_EVERY=<n>` | Captures every nth frame, also without F3. A file named `pause` in the folder of the captures stops it for as long as it is there |
| `XBE_CAPTURE_PRESENT=1` | A capture also holds `present.bmp`, the picture as the window gets it. Vulkan only |
| `XBE_VIRTUAL_PAD=<file>` | Attaches a virtual gamepad that takes its state from the file. `XBE_VIRTUAL_PAD2` attaches a second one |
| `XBE_PAD_TRACE=1` | Logs each change of the pad that the game reads |
| `XBE_PERF=1` | Logs lines that start with `perf:` once a second, and one for each late frame |
| `XBE_NO_SHADER_CACHE=1` | Neither reads nor writes `shadercache` |
| `XBE_NO_STATE_DIRTY=1`, `XBE_NO_DRAW_REUSE=1` | Each turns one speed-up of the renderer off, to measure it. With `XBE_PERF`, the files `no_state_dirty` and `no_draw_reuse` in the folder of the captures do the same while the game runs |
| `XBE_STATE_VERIFY=1` | Logs a write to the draw state that the first speed-up would miss |
| `XBE_D3D12_DEBUG=1` | Turns the debug layer of Direct3D 12 on |
| `XBE_DEVELOPER_DIR=<folder>` | macOS: the first start looks for Apple's tools in this folder alone |
| `XBE_LAUNCHER_SCRIPT=<file>`, `XBE_LAUNCHER_SHOTS=<folder>` | The test mode of the launcher. The [README](../README.md#launcher) lists its commands |
| `RECOMPLAUNCHER_DATA=<folder>` | The data folder, as above. RecompLauncher sets it |
| `RECOMPLAUNCHER_MODE=bigpicture` | The window has no border, whatever `display_mode` says. RecompLauncher sets it for a controller |

A line of the file of a virtual gamepad sets its whole state, and counts when its `seq` is a new number:

```
seq=1 buttons=start lx=0 ly=0 rx=0 ry=0 lt=0 rt=0
```

The buttons have the names of SDL, with a comma between two. A stick goes from -32768 to 32767, and down is positive. A trigger goes from 0 to 32767.

## Frame captures

A capture is a folder with the date and the time as its name. It holds:

- `frame.txt`, with one line for each draw of the frame: its targets, shaders, blending and constants. The number of these lines tells screens apart. In The Urbz, a movie has at most 6 draws, the main menu at least 50, and the first room 570 to 599.
- `final.bmp`, the frame of the game before it is cut and scaled for the window.
- `present.bmp`, with `XBE_CAPTURE_PRESENT=1`.
- The generated shaders of the frame, as HLSL.

Two captures in one second go into the same folder. The newest folder can still be in writing, so read the one before it.

## The bridge

`recomp bridge` talks to a game that runs with `XBE_BRIDGE=1`:

```
blood run recomp.main -- bridge status
blood run recomp.main -- bridge log --since 0
blood run recomp.main -- bridge frame out/first.png
blood run recomp.main -- bridge press start --frames 8
blood run recomp.main -- bridge read 0x00010000 64
blood run recomp.main -- bridge wait --until "u32@0x00321CA4!=0" --frames 600
```

- `status` gives the pid of the game, the frames, the renderer, the time since the start and the path of the log.
- `frame` writes the next picture. It has no bars and no window around it.
- `press` holds a button for a number of frames of the game, and `--until` ends the press at the first frame at which a condition holds.
- `wait` waits for a condition and holds no button.

A condition compares a number in the memory of the game. `blood run recomp.main -- bridge press --help` describes it. A condition that you need more than once gets a name in `tools/states.toml` of your game, and `--until <name>` then takes the name.

Count in frames of the game and not in seconds, because a loading screen takes another time on each computer. A state that holds is not always a finished screen. In The Urbz, a dialog lost a button that came in its first 20 frames.

## Measure

- Measure in a release build. A debug build measures its own log.
- Leave captures out of the time that you measure. A capture costs time.
- The first start after a build compiles shaders. Drop it from a series. An empty `shadercache` is not a cold start on macOS, because Metal keeps a cache of its own. The same route had 11 late frames with `shadercache` empty, and 56 with both caches cold ([#88](https://github.com/julian-perge/XboxXBERecomp/issues/88)).
- Another compiler or another game on the computer changes the result. `recomp check` says so and judges nothing then.
