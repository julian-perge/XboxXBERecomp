# Read the code of an XBE

A sentence about what the original code does is a guess until you have read that code. This page says how to open an XBE in [Ghidra](https://github.com/NationalSecurityAgency/ghidra), and how to answer the questions that a recomp asks most. Name the address of the function with each answer, such as `DrawMovieFrame at 0x00173220`.

## Open the XBE

There are two ways:

- The loader [ghidra-xbe](https://github.com/XboxDev/ghidra-xbe) reads the XBE itself. Its release fits one version of Ghidra, so build it for yours.
- `recomp` writes a flat PE file at the same addresses, with the translated functions and the names of your config as exports. Every Ghidra opens it:

```
blood run recomp.main -- xbe to-pe config/game.toml game.exe
```

Both files come from the game, so neither goes into a repository. Let the analysis finish before you trust a list of callers.

## Questions and answers

| Question | How to answer it |
| --- | --- |
| Which function uses this text? | Search the text, and list the references to its address |
| What does this function do? | Read the decompiled code. Quote the lines that prove it. A name that starts with `FUN_` is one of Ghidra and not of the game |
| How does it take its arguments? | Read the end of the function: `ret` leaves the stack to the caller, and `ret N` takes N bytes away. A register that is read before it is written is an argument. Then confirm it at a call |
| Who calls it? | List the references to it. A function in a table of functions has no call but only a data reference, so an empty list of callers does not mean that nobody uses it |
| Where is this constant? | Search the bytes for a float, such as `00 00 70 41` for 15.0, and the operands for a whole number. Open each hit, because data can have the same bytes |
| What is at this offset of a structure? | Search the operands for the offset, such as `+ 0x5ec`. The instructions show the size and the use |
| Does the game read this address? | List the references. None means that no instruction names the address. A pointer can still reach it |

- Write "not found" when a search gives nothing. Do not fill the gap.
- When Ghidra's signature and its decompiled code disagree, the instructions at the call decide.
- A decompiled function can be wrong about types. Check a number that matters in the instructions.

## From the code to the port

- `X86_FUNC(sub_XXXXXXXX)` in `src/game` replaces the function at that address, and `__imp__sub_XXXXXXXX` calls the original. [hooks.cpp](../templates/game/src/game/hooks.cpp) of the template shows one.
- `[[hook]]` in `config/game.toml` calls a function of yours at one instruction.
- `[[function]]`, `[[switch]]` and `data_ranges` correct what the translation got wrong. The placeholder [game.toml](../templates/game/config/game.toml) of the template describes each.
- `docs/deviations.md` of your game gets a row for each function that you replace: its name, what it does in the original and what it does now. `recomp docs` fails while a name is missing there. The template has no such file, so the first row makes it.
