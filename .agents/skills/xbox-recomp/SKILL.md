---
name: xbox-recomp
description: How to make, build, check and debug a static recompilation of an original Xbox game on the XboxXBERecomp SDK. Read it before you start a game from templates/game, name functions in config/game.toml, write a hook, add a check to tools/game, or look for the cause of a crash at a guest address, a stall before the first picture, a black or wrong picture, a wrong game speed or late frames. Read it also before you say what the original Xbox code does.
---

# Recomps on the XboxXBERecomp SDK

The knowledge is in the documents of the SDK, because people read them too. This file says which one you need, and how an agent works on a game.

When the SDK is a submodule, its paths start with `sdk/` in the folder of the game. When a document and the code disagree, the code is right. Fix the document in the same change.

## Which document

| Task | Read |
| --- | --- |
| Start a game, from a disc to the first picture | [docs/new-game.md](../../../docs/new-game.md), and follow its steps in order |
| Read a log, set a switch, take a frame capture, press a button in a running game | [docs/diagnostics.md](../../../docs/diagnostics.md) |
| Find a cause: no picture, a crash, a wrong picture, a wrong speed, late frames | [docs/faults.md](../../../docs/faults.md), before you form a theory |
| Say what the original code does, or name a function | [docs/retail-code.md](../../../docs/retail-code.md) |
| Give a game a check that needs no person | [docs/game-checks.md](../../../docs/game-checks.md) |
| Change the SDK, or run its tests | [AGENTS.md](../../../AGENTS.md) and [tests/README.md](../../../tests/README.md) |
| Pack and publish a game | [tests/README.md](../../../tests/README.md#a-release-of-a-game) |

`blood run recomp.main -- --help` lists the commands. `<command> --help` lists the options of one. Do not write a script for a job that `recomp` has.

## Rules

- **No file of a game leaves the computer.** That holds for a disc image, `default.xbe`, `assets`, `generated`, a PE file, a memory dump and a picture of a frame. Do not commit, push or upload one.
- **Do not change the XBE of the owner.** When its SHA-1 differs from the one in `tools/game/values.blood`, find out why. The port must run the file of the owner.
- **A stand-in proves the tools and not the game.** `recomp xbe stand-in` makes a build possible without a game. A green build on GitHub does not say that a hook sits at the start of a function, or that a picture is right.
- **Mark a guess as a guess.** A cause needs a log line, a frame, a stack or the code that shows it. Name what you did not test.
- **Start a game without its sound and its launcher** when no person asked for them: `XBE_MUTE=1` and `XBE_SKIP_LAUNCHER=1`.
- **End a game by its pid.** Read the pid from `blood run recomp.main -- bridge status`. A name can match the game of another session.
- **Never loosen a limit, a test or a check to get a pass.** Report the measured value.
- **Never edit `generated`.** Each build writes it again. Change `config/game.toml` or `src/game`.

## Habits that found causes

1. Read what the game wrote before you change code: the log first, then a frame capture.
2. Read the function in the XBE before you trust its name. One missing name of the XDK kept The Urbz from its first picture.
3. Ask whether the other games on the SDK show the fault. If so, it is in the SDK.
4. Change one thing, and see the same evidence change.
5. Write down each theory that the evidence refuted.

## What needs a person

A real controller, audible sound, a long play and the question whether a picture shows the right thing stay open until a person did them. Say so in your report.
