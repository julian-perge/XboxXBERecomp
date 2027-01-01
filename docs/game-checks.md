# Check a game without a person

`recomp check` starts a game, walks it to a scene through its bridge, and judges what it saw. It needs no window permission and no sound. This page says how a new game gets such a check. The template has one mode, `build`.

A good first goal is the first 3D scene that a new player reaches. It proves the loading, the input and the renderer, and each screen after it makes the walk slower.

## The files

The values of a game are Blood sources in `tools/game`. The SDK has the tools that read them.

| File | What it holds |
| --- | --- |
| `values.blood` | The names, the SHA-1 of the XBE, the modes and the places that repeat a value |
| `criteria.blood` | For each system, the modes with their criteria, and what the check does in the game. The two games have a file for each system |
| `limits.blood` | Each limit, with the words of the person who accepted it, or `.NotAccepted` |
| `walks.blood` | The steps of each walk, and how a check starts and stops the game |
| `tools/states.toml` | The conditions in the memory of the game that the walks wait for |

Take these files from [urbz-recomp](https://github.com/julian-perge/urbz-recomp/tree/master/tools/game), whose mode `scene` is the shortest, and change the values. `tools/blood/values` of the SDK declares each type.

## Find the states

A walk presses a button until a state holds. A state is a number in the memory of the game, such as the pointer to its main menu.

1. Start the game with `XBE_BRIDGE=1`, and walk by hand or with `recomp bridge press`.
2. Look in the XBE for the code that opens a screen, and for the address that it writes. [retail-code.md](retail-code.md) has the steps.
3. Read that address on the screen before, on the screen and on the screen after it:

```
blood run recomp.main -- bridge read 0x0035A748 4
```

4. Write the condition into `tools/states.toml`, with the place in the code in a comment:

```toml
[main_menu]
type = "u32"
address = 0x0035A748
op = "!="
value = 0
```

5. Try it in three walks: `blood run recomp.main -- bridge wait --until main_menu --frames 600`.

- A screen that is there is not always ready. When a press gets lost, wait for a number of frames and find the smallest one that works.
- Keep one test of the picture beside the state. The state says which screen has the input, and not what is drawn.
- A walk that ends at another place than before changes what the later criteria see. Read them again.

## Write the criteria

- Give each criterion one fact and one line. The report prints the measured value beside the limit.
- Judge the picture by its lit part, its brightness and its number of colours. That refuses a black and an empty picture. It does not say that the right thing is on it, so a person or a comparison with a picture of the console judges that once.
- A limit is a number that the owner of the game accepted. Write `.NotAccepted` until then. `recomp rules` fails when a commit changes a limit without a new quote.
- An act that needs a new picture cannot come after an act that leaves the captures paused, such as `Capture` or `Turns`, until a `PauseCaptures(false)`. `recomp rules` names the mode, the start and the act.
- See each criterion fail once. Take the program away, mask the picture, or stop the walk early.

## Run it

```
blood run recomp.main -- check --list
blood run recomp.main -- check build
```

`--list` prints the modes of your system. A mode that passed on a commit does not start the game again on that computer, unless you give `--again "<reason>"`. Commit before you run a mode, because only a pass of a commit without changes counts.

A start that only was slow because it compiled shaders gets a second start by itself, and that one decides the slow rows. A stop while the shaders compile in the first start is accepted, so do not work on it. A stop in a warm start fails. The section "Tools" of the README of the SDK has the details.

`--replay <folder>` judges the kept record of an earlier run again and starts no game. Use it while you write a criterion.
