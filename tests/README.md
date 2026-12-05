# Tests

Each test here is an oracle: it compares a part of the SDK with an independent implementation.
Run the oracle of a part before you merge a change to that part.

## x86 oracle

```
uv run tests/x86_oracle/run.py
```

It checks the x86 translation of `xbe_recomp` against [Unicorn](https://www.unicorn-engine.org), a second x86 implementation.
Run it before you merge a change in `tools/recomp` or `runtime/cpu`.
It needs `uv`, `clang`, `cmake` and `ninja` on PATH.
The first run builds `xbe_recomp` from this checkout into `out/x86_oracle`, which takes about 1 minute. A later run takes about 40 seconds on a 16-core PC.

What it runs:

- The conformance cases of sp00nznet/xboxrecomp (`tools/conformance/cases.py`), each with its boundary inputs.
- 200 cases of their fuzz generator (`tools/diff/fuzz.py`) with seed 1.
- The cases of this folder (`X87_CASES` and `local_cases` in `run.py`).
- 3000 cases of `fuzz_wide.py` with seed 1, each with three machine states. This generator covers what theirs does not: every operand width, memory operands, `bt` and its family, narrow `div` and `idiv`, `shld` and `shrd`, string instructions, the `lock` prefix, flag consumers after each flag producer, x87 with `fxch`, SSE and MMX.

How it works: all snippets go into one XBE. `xbe_recomp` translates it, and the output is compiled with `host.cpp` against `runtime/cpu/x86_ops.h`, with the compiler flags of a game build. Unicorn runs the same bytes from the same machine state. The script then compares the eight registers, CF, PF, ZF, SF, OF and DF, the x87 stack top, the x87 registers and the condition bits C3, C2 and C0, the MMX registers, the XMM registers, and each memory byte that changed.

It does not compare: AF, a flag that the instruction leaves undefined, the x87 exception flags, the x87 tags, C1, and the status bits of MXCSR. A fuzz snippet stops before an instruction that reads an undefined flag.

The output gives the count of instruction forms that ran (937 with the defaults). A form is a mnemonic with its operand kinds, such as `rcl r32,imm`. Look at this number when you change a generator: a green run proves only the forms it ran.

### Result

`PASS` and exit code 0 mean that every mismatch is in `known_mismatches.toml`. `FAIL` and exit code 1 mean that a mismatch is new. For a new mismatch the script prints the snippet, the first instruction after which the states differ (`>>`), and the values. It writes each case to `out/x86_oracle/failures` in the case format of sp00nznet/xboxrecomp, and `--case <file>` runs such a file again.

| Option | Use |
| --- | --- |
| `--only <text>` | Run only the snippets whose name holds the text, and print the known mismatches in full |
| `--case <file>` | Run only this case file |
| `--seed N`, `--wide-cases N`, `--reference-cases N` | Change the fuzz run |
| `--recomp <path>` | Test an `xbe_recomp` that is already built |
| `--show N` | Examples to print for each mismatch (default 2) |

### When a mismatch is new

1. Find which side is wrong. The Intel manual or a native run on an x86 PC decides. Unicorn is wrong in some cases.
2. `xbe_recomp` is wrong: fix it, or open an issue and add a `[[known]]` entry with the issue number. `keys` are patterns for `<instruction form>:<field>`. `snippets` limits the entry to snippets with those names.
3. Unicorn is wrong: add an `[[oracle_defect]]` entry with the reason. `runs` names runs to skip. `instructions` with `flags` names flags that are not compared after those instructions.

When you fix a known issue, remove its `[[known]]` entry in the same change. A default run prints a note for each known entry that did not occur.

### Vendored files

`x86_oracle/third_party/xboxrecomp` holds unchanged files of sp00nznet/xboxrecomp at commit 37b61d5 with their licence: the conformance case list (`tools/conformance/cases.py`) and the package of the fuzz generator (`tools/diff`).
