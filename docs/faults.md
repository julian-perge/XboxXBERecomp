# Find the cause of a fault

This page describes how faults of games on this SDK were found. Read the part that fits what you see, and look at the evidence that it names before you change code.

Start with three questions:

- What does the game write itself? Read the log and a [frame capture](diagnostics.md#frame-captures) first.
- What does the function do in the XBE? A name in `config/game.toml` is a claim until you have [read the code](retail-code.md).
- Does another game on the SDK show the same? Then the fault is in the SDK and not in your game.

## No picture and no error

The process lives, uses little of the processor, and draws no frame. A thread of the game waits for something that never comes.

1. Ask twice for `blood run recomp.main -- bridge status`. The count of the frames stands still.
2. Print the stack of each thread, with the `pid` that `bridge status` prints. On macOS: `lldb -p <pid> --batch -o "bt all"`. On Linux: `gdb -p <pid> -batch -ex "thread apply all bt"`. Install `gdb` first when it is missing. The functions of the game have their address as name, such as `sub_00012345`.
3. Find the thread that draws, and read in the XBE what it waits for.

In The Urbz, the name `D3DDevice_InsertCallback` was missing in `config/game.toml`. The game gives Direct3D a function that must be called later. Nobody called it, and the thread waited for ever.

## A name of the XDK is missing or wrong

The runtime replaces functions of the XDK by their names in `config/game.toml`. When a name has the address 0, the game runs its own copy of that function. That copy expects the hardware of the console, and it crashes or does nothing. When the runtime itself needs a function without an address, the log says `guest trap at ...: not in this image`.

1. Take the address of the crash from the log, and find its function in the XBE.
2. Look at the section. A function in `D3D`, `DSOUND`, `XGRPH` or another library section is one of the XDK.
3. Find its name. The other functions of the library, its callers and the same function in a named config of a game with a near XDK build help.
4. Write the address behind the name in `[symbols]`, and build again.
5. When the runtime has no function of that name, it belongs into `runtime/xdk` of the SDK.

- **A name can be wrong for this SDK.** One name can stand for functions that take their arguments in different ways. Compare the arguments and the end of the function (`ret` or `ret N`) with the function in `runtime/xdk`. In The Urbz, a name stood at a wrapper with three arguments where the SDK has the form with two registers. Such a name stays 0, with the reason in a comment.
- **A new scan loses the names that you wrote.** `xbe_symbols` writes the whole file again. Keep the old file, and compare both.
- **A library with link time code generation** (its name in `xbe info` ends with `LTCG`) takes arguments in registers. `[abi]` in the config describes them.

## An indirect call to unknown code

The log says `indirect call to ... has no recompiled function`. The translation did not see that this place is a function. The file `icall-misses.txt` beside the log gets a line for it, with the address of the function and the address that it returns to, such as `0x1A2B0 0x4C5D6`. `<logs folder>` is the folder `logs` beside the program.

```
blood run recomp.main -- config add-misses config/game.toml <logs folder>/icall-misses.txt
```

Then build again. A game can need several rounds.

## The game does not accept its disc

Seen in The Sims: Bustin' Out. The game starts, opens the same file again and again, and never mounts the drive `Z:`. A debug build logs `launch of ... refused`. The XAPI of the game asks the DVD drive whether the disc is genuine, and goes back to the dashboard when the answer is wrong.

The runtime answers the first question, for the authentication page of the disc. Some games also read the control data of the disc and check a signature of Microsoft in it, which no image can have. Then a hook of the game answers for the whole check. [xbe-redump.md](https://github.com/julian-perge/bustinout-recomp/blob/master/docs/xbe-redump.md) of The Sims: Bustin' Out describes the function and the hook. Do not change the XBE for it.

## A wrong or black picture

1. Take a capture with `XBE_CAPTURE_DIR` and `XBE_CAPTURE_PRESENT=1`. When `final.bmp` is right and `present.bmp` is wrong, the fault is after the frame of the game: its crop, its bars or the window.
2. When `final.bmp` is wrong, look in `frame.txt` for the first draw that is missing or wrong. Its line names the shaders and the constants.
3. Compare the renderers when you have Windows: the same scene in Direct3D 12, Direct3D 11 and Vulkan. A fault in one of them is a fault of that renderer.

- **A 480-line frame with black rows.** A game can draw fewer lines than the frame has. Bustin' Out and The Urbz draw 448. `picture_top` and `picture_height` of `app::kGame` name the rows with the picture.
- **Points are missing on macOS.** MoltenVK has no geometry shaders, so the renderer skips points there.
- **A picture that changes from run to run** can be right. Run the unchanged code in the same scene a few times before you call a difference a fault.

## The game runs too fast

A console game often moves things by a fixed step in each frame. It is right at 60 frames per second and too fast above that. Leave `fps_cap` at 60 until each such place is known. The documents about the frame rate of [bustinout-recomp](https://github.com/julian-perge/bustinout-recomp/blob/master/docs/frame-rate.md) and [urbz-recomp](https://github.com/julian-perge/urbz-recomp/blob/master/docs/frame-rate.md) show how these places were found and changed.

## Late frames

`XBE_PERF=1` logs a line for each late frame, with the time of the game and the time until the picture was shown. Ask first which part was late:

- A late frame in a scene that you see for the first time often comes from shaders that are compiled. In one session of Bustin' Out with a cold cache, 40 of 61 late frames did ([#88](https://github.com/julian-perge/XboxXBERecomp/issues/88)). Go there twice, and judge the second visit.
- A late frame with much time of the game comes from the code of the game. Name the function and measure one call before you change it.

## A save of a console does not load

Seen in The Sims: Bustin' Out ([#131](https://github.com/julian-perge/XboxXBERecomp/issues/131)): it ends its saves with a signature, and refuses a save with another one as "Unable to load saved game". The signature comes from a key of the console, and the runtime has zeros in its place (`XboxSignatureKey`). So a save that the recomp wrote loads, and one of a console loads only after it was signed again.

## A computer with an ARM processor

- x86 has a strong memory model, and ARM a weakly ordered one ([Microsoft on moving C++ code to ARM](https://learn.microsoft.com/en-us/cpp/build/common-visual-cpp-arm-migration-issues)). A thread can so see the writes of another one in another order. A rare fault with several threads can come from that. No game here has shown one.
- An atomic instruction on a number that crosses a block of 16 bytes is not fully atomic ([#62](https://github.com/julian-perge/XboxXBERecomp/issues/62)).
- An invalid operation of SSE or x87 gives a NaN with another sign ([#61](https://github.com/julian-perge/XboxXBERecomp/issues/61)). Only code that reads the bits sees it.

## After the fix

- Put the program that proved the fix into a test. `rules.fixes` in [tests/README.md](../tests/README.md) says where.
- See the test fail without the fix.
- Write down a theory that the evidence refuted, so that nobody tries it again.
