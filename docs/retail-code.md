# Read the code of an XBE

A sentence about what the original code does is a guess until you have read that code. This page says how to open an XBE in [Ghidra](https://github.com/NationalSecurityAgency/ghidra), and how to answer the questions that a recomp asks most. Name the address of the function with each answer, such as `DrawMovieFrame at 0x00173220`.

## Open the XBE

There are two ways:

- The loader [ghidra-xbe](https://github.com/XboxDev/ghidra-xbe) reads the XBE itself. The name of [its release file](https://github.com/XboxDev/ghidra-xbe/releases) says for which version of Ghidra it was built, such as `ghidra_12.1.4_PUBLIC`. For another version, build it from its source.
- `recomp` writes a flat PE file at the same addresses, with the translated functions and the names of your config as exports. Ghidra opens it without another loader:

```
blood run recomp.main -- xbe to-pe config/game.toml game.exe
```

Both files come from the game, so neither goes into a repository. Let the analysis finish before you trust a list of callers.

For a first look at one function you need no Ghidra. After a build, the folder `generated/game` has the translated code, and each instruction of the XBE stands there as a comment. Search for the address, such as `00054320`.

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

- `X86_FUNC(sub_XXXXXXXX)` in `src/game` replaces the function at that address, and `__imp__sub_XXXXXXXX` calls the original. [hooks.cpp](../templates/game/src/game/hooks.cpp) of the template shows one. When a function returns a 32-bit integer or a pointer of the Xbox, the value is in `ctx.eax`, so this line behind the call of the original changes the returned value: `ctx.eax += 1;`
- To see on macOS and Linux that a replacement is in the build, search for its `sub_XXXXXXXX` in `<PROGRAM>_binding.cpp`, in the folder of the build such as `out/build/linux-release`. That file lists the functions that the program gives to the game code. Whether the replacement does the right thing shows only in a running game.
- `[[hook]]` in `config/game.toml` calls a function of yours at one instruction.
- `[[function]]`, `[[switch]]` and `data_ranges` correct what the translation got wrong. The placeholder [game.toml](../templates/game/config/game.toml) of the template describes each.
- A function that the translation missed can stand in the config in two forms. A line `"0x00123450" = ""` in the table `[functions]` gives only its address, and `config add-misses` writes this form. A table `[[function]]` with `at = 0x00123450` can also have an `end`. Use it when the translation runs past the end of a function or into the next one.
- `docs/deviations.md` of your game gets a row for each function that you replace. `recomp docs` fails while a name is missing there, and it cannot judge the words. The template has no such file, so write it with the first row:

```
# Where the port changes the original game

| Function | What it does in the original | What it does here, and why |
| --- | --- | --- |
| `sub_00054320` | Asks the DVD drive whether the disc is genuine | Says yes, because no computer has that drive |
```
