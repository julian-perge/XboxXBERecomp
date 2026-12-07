#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = ["unicorn==2.1.4", "capstone==5.0.9"]
# ///
import argparse
import concurrent.futures
import fnmatch
import json
import math
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tomllib
from dataclasses import dataclass, field
from pathlib import Path
from unittest import mock

import capstone
import fuzz_wide
from capstone import x86_const as cs_x86
from unicorn import UC_ARCH_X86, UC_ERR_EXCEPTION, UC_HOOK_CODE, UC_MODE_32, Uc, UcError
from unicorn import x86_const as uc_x86

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
REFERENCE = HERE / "third_party" / "xboxrecomp"

IMAGE_BASE = 0x10000
TEXT = 0x11000
STOP = 0x00F00000
DATA = 0x8000
DATA_SIZE = 0x4000
SCRATCH = DATA + 0x100
STACK_TOP = DATA + 0x3000
INSTRUCTION_LIMIT = 20000

REGS = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
UC_REGS = {name: getattr(uc_x86, "UC_X86_REG_" + name.upper()) for name in REGS}
EFLAGS_BIT = {"cf": 0, "pf": 2, "zf": 6, "sf": 7, "df": 10, "of": 11}
HOST_FLAG_BIT = {"cf": 0, "zf": 1, "sf": 2, "of": 3, "pf": 4, "df": 5}
ARITHMETIC_FLAGS = ("cf", "pf", "zf", "sf", "of")
MODELLED_EFLAGS = sum(1 << bit for bit in EFLAGS_BIT.values())

SHIFTS = {"shl", "sal", "shr", "sar"}
ROTATES = {"rol", "ror"}
CARRY_ROTATES = {"rcl", "rcr"}
DOUBLE_SHIFTS = {"shld", "shrd"}
BIT_TESTS = {"bt", "bts", "btr", "btc"}
COPIES_OF_UNCOMPARED_STATE = {"fnstsw", "pushfd", "lahf"}
X87_EFLAGS_COMPARES = {"fcomi", "fcomip", "fucomi", "fucomip", "fcompi", "fucompi"}
X87_CONDITION_SETTERS = {"fxam": 0x4500, "ftst": 0x4500, "fprem": 0x4500, "fprem1": 0x4500}
X87_CONDITION_SETTERS |= dict.fromkeys(("fsin", "fcos", "fsincos", "fptan"), 0x0400)
X87_CONDITION_KEEPERS = {"fnstsw", "fnop", "wait", *X87_EFLAGS_COMPARES}
CONDITION_READS = {
    "o": {"of"}, "no": {"of"}, "b": {"cf"}, "ae": {"cf"}, "nb": {"cf"}, "e": {"zf"}, "ne": {"zf"},
    "be": {"cf", "zf"}, "a": {"cf", "zf"}, "nbe": {"cf", "zf"}, "s": {"sf"}, "ns": {"sf"},
    "p": {"pf"}, "np": {"pf"}, "u": {"pf"}, "nu": {"pf"}, "l": {"sf", "of"}, "ge": {"sf", "of"},
    "le": {"zf", "sf", "of"}, "g": {"zf", "sf", "of"},
}  # fmt: skip


def capstone_flag_mask(prefixes, flag):
    return sum(getattr(cs_x86, f"X86_EFLAGS_{prefix}_{flag.upper()}", 0) for prefix in prefixes)


STATIC_DEFINES = {
    flag: capstone_flag_mask(("MODIFY", "SET", "RESET"), flag) for flag in ARITHMETIC_FLAGS
}
STATIC_UNDEFINES = {flag: capstone_flag_mask(("UNDEFINED",), flag) for flag in ARITHMETIC_FLAGS}


@dataclass
class State:
    status: str = "ok"
    fault_offset: int = -1
    regs: dict = field(default_factory=dict)
    flags: dict = field(default_factory=dict)
    defined: frozenset = frozenset()
    top: int = 0
    condition: int = 0
    condition_defined: int = 0
    st: list = field(default_factory=list)
    mm: list = field(default_factory=list)
    xmm: list = field(default_factory=list)
    dirty: dict = field(default_factory=dict)


@dataclass
class Run:
    label: str
    regs: dict
    flags: int = 0
    fill: int = 0
    patches: list = field(default_factory=list)
    xmm: list = field(default_factory=lambda: [0] * 8)
    mm: list = field(default_factory=lambda: [0] * 8)
    fcw: int = 0x027F
    expect: State | None = None
    got: State | None = None


@dataclass
class Snippet:
    name: str
    source: str
    code: bytes
    tol: float = 0.0
    runs: list = field(default_factory=list)
    va: int = 0
    insns: list = field(default_factory=list)
    uses_x87: bool = False
    uses_mmx: bool = False


def die(message):
    sys.exit(f"x86 oracle: {message}")


def sh(command):
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        die(f"command failed with exit code {result.returncode}: {' '.join(map(str, command))}")
    return result.stdout


def fill_patches(seed):
    return [(DATA + offset, data) for offset, data in fuzz_wide.table()] if seed else []


def fill_bytes(seed):
    if not seed:
        return bytes(DATA_SIZE)
    out = bytearray(DATA_SIZE)
    x = seed
    for i in range(DATA_SIZE):
        x = (x * 1664525 + 1013904223) & 0xFFFFFFFF
        out[i] = x >> 24
    for address, data in fill_patches(seed):
        out[address - DATA : address - DATA + len(data)] = data
    return bytes(out)


def decoder():
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    return md


DECODER = decoder()


def instruction_form(insn):
    parts = []
    for op in insn.operands:
        if op.type == cs_x86.X86_OP_REG:
            name = insn.reg_name(op.reg)
            if name.startswith("st"):
                parts.append("st")
            elif name.startswith("xmm"):
                parts.append("xmm")
            elif name.startswith("mm"):
                parts.append("mm")
            else:
                parts.append(f"r{op.size * 8}")
        elif op.type == cs_x86.X86_OP_MEM:
            parts.append(f"m{op.size * 8}")
        elif op.type == cs_x86.X86_OP_IMM:
            parts.append("imm")
    return insn.mnemonic + (" " + ",".join(parts) if parts else "")


def instruction_groups(insn):
    return {insn.group_name(group) for group in insn.groups}


def is_x87(insn):
    return insn.mnemonic.startswith("f") or insn.mnemonic == "wait"


def touches_mmx(insn):
    if "mmx" in instruction_groups(insn) or insn.mnemonic in ("cvtpi2ps", "cvtps2pi", "cvttps2pi"):
        return True
    return any(
        op.type == cs_x86.X86_OP_REG and insn.reg_name(op.reg).startswith("mm")
        for op in insn.operands
    )


def touches_vector(insn):
    if instruction_groups(insn) & {"sse1", "sse2", "mmx"}:
        return True
    return any(
        op.type == cs_x86.X86_OP_REG and insn.reg_name(op.reg).startswith(("mm", "xmm"))
        for op in insn.operands
    )


def decode_snippet(snippet):
    snippet.insns = list(DECODER.disasm(snippet.code, 0))
    decoded = sum(insn.size for insn in snippet.insns)
    if decoded != len(snippet.code):
        die(f"{snippet.name}: capstone decodes {decoded} of {len(snippet.code)} bytes")
    snippet.uses_x87 = any(is_x87(insn) for insn in snippet.insns)
    snippet.uses_mmx = any(touches_mmx(insn) for insn in snippet.insns)


def shift_count(insn, uc, operand):
    if len(insn.operands) <= operand:
        return 1
    op = insn.operands[operand]
    if op.type == cs_x86.X86_OP_IMM:
        return op.imm & 0xFF
    return uc.reg_read(uc_x86.UC_X86_REG_ECX) & 0xFF


def flags_read(insn, uc):
    name = insn.mnemonic.split()[-1]
    if name in ("adc", "sbb", "cmc"):
        return {"cf"}
    if name in CARRY_ROTATES:
        return {"cf"} if shift_count(insn, uc, 1) & 31 else set()
    if name == "lahf":
        return {"cf", "pf", "zf", "sf"}
    if name in ("pushfd", "pushf"):
        return set(ARITHMETIC_FLAGS)
    if name in ("loope", "loopne"):
        return {"zf"}
    for prefix in ("fcmov", "cmov", "set", "j"):
        if name.startswith(prefix):
            return CONDITION_READS.get(name[len(prefix) :], set())
    return set()


def flag_effect(insn, uc):
    name = insn.mnemonic.split()[-1]
    every = set(ARITHMETIC_FLAGS)
    if is_x87(insn):
        return (every, set()) if name in X87_EFLAGS_COMPARES else (set(), set())
    if touches_vector(insn):
        return (every, set()) if name in ("comiss", "ucomiss") else (set(), set())
    width = insn.operands[0].size * 8 if insn.operands else 32
    if name in SHIFTS:
        count = shift_count(insn, uc, 1) & 31
        if not count:
            return set(), set()
        defined = {"cf", "pf", "zf", "sf"}
        if count == 1:
            defined.add("of")
        if name != "sar" and count >= width:
            defined.discard("cf")
        return defined, every - defined
    if name in ROTATES:
        count = shift_count(insn, uc, 1) & 31
        if not count:
            return set(), set()
        return ({"cf", "of"}, set()) if count == 1 else ({"cf"}, {"of"})
    if name in CARRY_ROTATES:
        count = shift_count(insn, uc, 1) & 31
        if not count:
            return set(), set()
        return ({"cf", "of"}, set()) if count == 1 else ({"cf"}, {"of"})
    if name in DOUBLE_SHIFTS:
        count = shift_count(insn, uc, 2) & 31
        if not count:
            return set(), set()
        if count > width:
            return set(), every
        defined = {"cf", "pf", "zf", "sf"}
        if count == 1:
            defined.add("of")
        return defined, every - defined
    if name in BIT_TESTS:
        return {"cf"}, {"of", "sf", "pf"}
    if name in ("bsf", "bsr"):
        return {"zf"}, every - {"zf"}
    if name in ("mul", "imul"):
        return {"cf", "of"}, {"zf", "sf", "pf"}
    if name in ("div", "idiv"):
        return set(), every
    if name == "cmpxchg8b":
        return {"zf"}, set()
    repeated = insn.mnemonic.startswith("rep")
    if repeated and name[:4] in ("cmps", "scas") and uc.reg_read(uc_x86.UC_X86_REG_ECX) == 0:
        return set(), set()
    defined = {flag for flag in ARITHMETIC_FLAGS if insn.eflags & STATIC_DEFINES[flag]}
    undefined = {flag for flag in ARITHMETIC_FLAGS if insn.eflags & STATIC_UNDEFINES[flag]}
    return defined, undefined - defined


def extended_to_double_bits(mantissa, sign_exponent):
    negative = sign_exponent >> 15
    exponent = sign_exponent & 0x7FFF
    if exponent == 0x7FFF:
        value = math.inf if (mantissa << 1) & 0xFFFFFFFFFFFFFFFF == 0 else math.nan
    elif mantissa == 0:
        value = 0.0
    else:
        try:
            value = math.ldexp(mantissa, exponent - 16383 - 63)
        except OverflowError:
            value = math.inf
    if negative:
        value = -value
    return struct.unpack("<Q", struct.pack("<d", value))[0]


class Oracle:
    def __init__(self, unicorn_wrong_flags):
        self.unicorn_wrong_flags = unicorn_wrong_flags
        self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        self.uc.mem_map(TEXT, 0x10000)
        self.uc.mem_map(DATA, DATA_SIZE)
        self.uc.hook_add(UC_HOOK_CODE, self.on_instruction)
        self.fills = {}
        self.loaded = None
        self.by_offset = {}
        self.defined = set()
        self.forms = set()
        self.executed = 0
        self.undefined_read = None
        self.condition_defined = 0

    def fill(self, seed):
        if seed not in self.fills:
            self.fills[seed] = fill_bytes(seed)
        return self.fills[seed]

    def initial_memory(self, run):
        image = self.fill(run.fill)
        if run.patches:
            image = bytearray(image)
            for address, data in run.patches:
                image[address - DATA : address - DATA + len(data)] = data
            image = bytes(image)
        return image

    def on_instruction(self, uc, address, size, user_data):
        insn = self.by_offset.get(address - TEXT)
        if insn is None:
            return
        self.executed += 1
        if flags_read(insn, uc) - self.defined:
            self.undefined_read = address - TEXT
            uc.emu_stop()
            return
        if is_x87(insn) and insn.mnemonic not in X87_CONDITION_KEEPERS:
            compares = insn.mnemonic.startswith(("fcom", "fucom", "ficom"))
            self.condition_defined = (
                0x4500 if compares else X87_CONDITION_SETTERS.get(insn.mnemonic, 0)
            )
        defined, undefined = flag_effect(insn, uc)
        self.defined |= defined
        self.defined -= undefined | self.unicorn_wrong_flags.get(insn.mnemonic, set())
        self.forms.add(instruction_form(insn))

    def load(self, snippet):
        if self.loaded is snippet.code:
            return
        if len(snippet.code) + 16 > 0x10000:
            die(f"{snippet.name}: code is larger than the oracle's code pages")
        self.uc.mem_write(TEXT, snippet.code + b"\x90" * 16)
        self.uc.ctl_remove_cache(TEXT, TEXT + len(snippet.code) + 16)
        self.by_offset = {insn.address: insn for insn in snippet.insns}
        self.loaded = snippet.code

    def run(self, snippet, run):
        uc = self.uc
        self.load(snippet)
        before = self.initial_memory(run)
        uc.mem_write(DATA, before)
        for name in REGS:
            uc.reg_write(UC_REGS[name], run.regs[name])
        uc.reg_write(uc_x86.UC_X86_REG_EFLAGS, 0x202 | run.flags)
        for i in range(8):
            uc.reg_write(uc_x86.UC_X86_REG_FP0 + i, (run.mm[i], 0xFFFF))
            uc.reg_write(uc_x86.UC_X86_REG_XMM0 + i, run.xmm[i])
        uc.reg_write(uc_x86.UC_X86_REG_FPCW, run.fcw)
        uc.reg_write(uc_x86.UC_X86_REG_FPSW, 0)
        uc.reg_write(uc_x86.UC_X86_REG_FPTAG, 0xFFFF)
        uc.reg_write(uc_x86.UC_X86_REG_MXCSR, 0x1F80)
        self.defined = set(ARITHMETIC_FLAGS)
        self.executed = 0
        self.undefined_read = None
        self.condition_defined = 0
        end = TEXT + len(snippet.code)
        state = State()
        raised = None
        try:
            uc.emu_start(TEXT, end, count=INSTRUCTION_LIMIT)
        except UcError as error:
            raised = error.errno
        eip = uc.reg_read(uc_x86.UC_X86_REG_EIP)
        if self.undefined_read is not None:
            state.status = "undefined-flag"
            state.fault_offset = self.undefined_read
            return state
        if raised is not None or eip != end:
            state.fault_offset = eip - TEXT
            insn = self.by_offset.get(state.fault_offset)
            divides = insn is not None and insn.mnemonic in ("div", "idiv")
            if divides and raised in (None, UC_ERR_EXCEPTION) and self.executed < INSTRUCTION_LIMIT:
                state.status = "divide-error"
            elif raised is None and self.executed >= INSTRUCTION_LIMIT:
                state.status = "timeout"
            else:
                state.status = "fault"
            return state
        state.regs = {name: uc.reg_read(UC_REGS[name]) for name in REGS}
        eflags = uc.reg_read(uc_x86.UC_X86_REG_EFLAGS)
        state.flags = {name: (eflags >> bit) & 1 for name, bit in EFLAGS_BIT.items()}
        state.defined = frozenset(self.defined)
        status_word = uc.reg_read(uc_x86.UC_X86_REG_FPSW)
        tags = uc.reg_read(uc_x86.UC_X86_REG_FPTAG)
        state.top = (status_word >> 11) & 7
        state.condition = status_word & 0x4500
        state.condition_defined = self.condition_defined
        for i in range(8):
            physical = (state.top + i) & 7
            live = (tags >> (2 * physical)) & 3 != 3
            state.st.append(
                extended_to_double_bits(*uc.reg_read(uc_x86.UC_X86_REG_FP0 + physical))
                if live
                else None
            )
        state.mm = [uc.reg_read(uc_x86.UC_X86_REG_FP0 + i)[0] for i in range(8)]
        state.xmm = [uc.reg_read(uc_x86.UC_X86_REG_XMM0 + i) for i in range(8)]
        after = bytes(uc.mem_read(DATA, DATA_SIZE))
        if after != before:
            for chunk in range(0, DATA_SIZE, 256):
                if after[chunk : chunk + 256] != before[chunk : chunk + 256]:
                    for i in range(chunk, chunk + 256):
                        if after[i] != before[i]:
                            state.dirty[DATA + i] = after[i]
        return state


def elf_text_and_symbols(blob):
    (section_offset,) = struct.unpack_from("<I", blob, 0x20)
    entry_size, count, names_index = struct.unpack_from("<HHH", blob, 0x2E)
    sections = [
        struct.unpack_from("<10I", blob, section_offset + i * entry_size) for i in range(count)
    ]
    names_at = sections[names_index][4]

    def text_at(table, offset):
        return blob[table + offset : blob.index(b"\0", table + offset)].decode()

    text = b""
    text_index = -1
    symbols = {}
    for index, section in enumerate(sections):
        name = text_at(names_at, section[0])
        if name == ".text":
            text = blob[section[4] : section[4] + section[5]]
            text_index = index
        if name.startswith(".rel") and section[5]:
            die(f"the assembled snippets need relocations ({name}): a symbol is undefined")
    for section in sections:
        if section[1] != 2:
            continue
        strings_at = sections[section[6]][4]
        for at in range(section[4], section[4] + section[5], 16):
            name, value, _, _, _, shndx = struct.unpack_from("<IIIBBH", blob, at)
            if shndx == text_index and name:
                symbols[text_at(strings_at, name)] = value
    return text, symbols


def assemble(clang, work, sources):
    lines = [".intel_syntax noprefix", ".text"]
    for i, source in enumerate(sources):
        lines.append(f"oracle_snippet_{i}:")
        lines += [line.replace("@", f".Loracle_{i}_") for line in source]
    lines.append(f"oracle_snippet_{len(sources)}:")
    path = work / "snippets.s"
    path.write_text("\n".join(lines) + "\n", encoding="ascii")
    obj = work / "snippets.o"
    sh(
        [
            clang,
            "--target=i386-unknown-linux-gnu",
            "-c",
            "-x",
            "assembler",
            str(path),
            "-o",
            str(obj),
        ]
    )
    text, symbols = elf_text_and_symbols(obj.read_bytes())
    bounds = [symbols[f"oracle_snippet_{i}"] for i in range(len(sources) + 1)]
    return [text[bounds[i] : bounds[i + 1]] for i in range(len(sources))]


def masm_to_llvm(line):
    return re.sub(r"\b([0-9][0-9A-Fa-f]*)h\b", lambda m: "0x" + m.group(1), line)


def base_regs(**overrides):
    regs = dict.fromkeys(REGS, 0)
    regs["esp"] = STACK_TOP
    regs.update(overrides)
    return regs


X87_PAIRS = [
    (1.0, 2.0),
    (2.0, 1.0),
    (-3.25, 0.5),
    (0.5, -3.25),
    (100.0, 7.0),
    (0.0, 1.0),
    (1.0, 0.0),
    (-0.0, 1.0),
]
X87_PAIRS += [
    (2.5, 2.0),
    (-2.5, 2.0),
    (0.5, 0.5),
    (-1.0, -1.0),
    (1e10, 3.0),
    (1e-10, 3.0),
    (65536.0, 256.0),
]
LOAD_B_THEN_A = ["fld qword ptr [eax+16]", "fld qword ptr [eax]"]
CONTROL_WORD_AT = "word ptr [eax+32]"
MXCSR_AT = "dword ptr [eax+32]"
X87_CASES = {
    "fscale": ([*LOAD_B_THEN_A, "fscale"], 0.0),
    "fxtract": (["fld qword ptr [eax]", "fxtract"], 0.0),
    "fyl2x": ([*LOAD_B_THEN_A, "fabs", "fyl2x"], 1e-15),
    "f2xm1": (["fld qword ptr [eax]", "f2xm1"], 1e-15),
    "fpatan": ([*LOAD_B_THEN_A, "fpatan"], 1e-15),
    "fcom_st1": ([*LOAD_B_THEN_A, "fcom st(1)"], 0.0),
    "fcomp_st1": ([*LOAD_B_THEN_A, "fcomp st(1)"], 0.0),
    "fucom_st1": ([*LOAD_B_THEN_A, "fucom st(1)"], 0.0),
    "fucomp_st1": ([*LOAD_B_THEN_A, "fucomp st(1)"], 0.0),
    "fcom_m64": (["fld qword ptr [eax]", "fcom qword ptr [eax+16]"], 0.0),
    "fild_fistp_m64": (["fild qword ptr [eax]", "fistp qword ptr [eax+40]"], 0.0),
    "fldpi_fstp_m80": (["fldpi", "fstp xword ptr [eax+40]"], 0.0),
    "x87_round_down_fsqrt": (
        [
            f"mov {CONTROL_WORD_AT}, 0x67f",
            f"fldcw {CONTROL_WORD_AT}",
            "fld qword ptr [eax]",
            "fabs",
            "fsqrt",
        ],
        0.0,
    ),
    "x87_round_up_fdiv": (
        [
            f"mov {CONTROL_WORD_AT}, 0xa7f",
            f"fldcw {CONTROL_WORD_AT}",
            "fld qword ptr [eax]",
            "fdiv qword ptr [eax+16]",
        ],
        0.0,
    ),
    "x87_single_precision_fdiv": (
        [
            f"mov {CONTROL_WORD_AT}, 0x7f",
            f"fldcw {CONTROL_WORD_AT}",
            "fld qword ptr [eax]",
            "fdiv qword ptr [eax+16]",
        ],
        0.0,
    ),
    "mxcsr_round_down_cvtss2si": (
        [
            "fld qword ptr [eax]",
            "fstp dword ptr [eax+40]",
            f"mov {MXCSR_AT}, 0x3f80",
            f"ldmxcsr {MXCSR_AT}",
            "cvtss2si ecx, dword ptr [eax+40]",
            f"mov {MXCSR_AT}, 0x1f80",
            f"ldmxcsr {MXCSR_AT}",
        ],
        0.0,
    ),
}
WORD_PAIRS = [
    (0x1234, 0xABCD),
    (0x8000, 0x0001),
    (0xFFFF, 0x0000),
    (0x0001, 0x8000),
    (0x7FFF, 0xFFFF),
]


SPLIT16 = "word ptr [0x810f]"
SPLIT32 = "dword ptr [0x810e]"
SPLIT64 = "qword ptr [0x81bc]"
SPLIT64_HALVES = ("dword ptr [0x81bc]", "dword ptr [0x81c0]")
SPLIT_ATOMIC_CASES = {
    "split_lock_add_m32": [f"mov {SPLIT32}, eax", f"lock add {SPLIT32}, ecx"],
    "split_lock_inc_m16": [f"mov {SPLIT16}, ax", f"lock inc {SPLIT16}"],
    "split_xchg_m32": [f"mov {SPLIT32}, eax", f"xchg {SPLIT32}, ecx"],
    "split_xchg_m16": [f"mov {SPLIT16}, ax", f"xchg {SPLIT16}, cx"],
    "split_lock_xadd_m32": [f"mov {SPLIT32}, eax", f"lock xadd {SPLIT32}, ecx"],
    "split_lock_xadd_m16": [f"mov {SPLIT16}, ax", f"lock xadd {SPLIT16}, cx"],
    "split_lock_cmpxchg_m16_equal": [f"mov {SPLIT16}, ax", f"lock cmpxchg {SPLIT16}, cx"],
    "split_lock_bts_m16": [f"mov {SPLIT16}, ax", f"lock bts {SPLIT16}, 9"],
    "split_cmpxchg_m32_equal": [f"mov {SPLIT32}, eax", f"cmpxchg {SPLIT32}, ecx"],
    "split_lock_cmpxchg_m32_differs": [
        f"mov {SPLIT32}, ecx",
        "not eax",
        f"lock cmpxchg {SPLIT32}, edx",
    ],
    "split_lock_bts_m32": [f"mov {SPLIT32}, eax", f"lock bts {SPLIT32}, 5"],
    "split_lock_btr_m32": [f"mov {SPLIT32}, eax", f"lock btr {SPLIT32}, 31"],
    "split_lock_btc_m32": [f"mov {SPLIT32}, eax", f"lock btc {SPLIT32}, 16"],
    "split_cmpxchg8b_equal": [
        f"mov {SPLIT64_HALVES[0]}, eax",
        f"mov {SPLIT64_HALVES[1]}, ecx",
        "mov edx, ecx",
        "mov ebx, eax",
        "not ebx",
        f"cmpxchg8b {SPLIT64}",
    ],
    "split_lock_cmpxchg8b_differs": [
        f"mov {SPLIT64_HALVES[0]}, ecx",
        f"mov {SPLIT64_HALVES[1]}, eax",
        "mov edx, 0x55555555",
        "mov ebx, 0x11111111",
        f"lock cmpxchg8b {SPLIT64}",
    ],
}
SPLIT_PAIRS = [
    (0x12345678, 0x9ABCDEF0),
    (0xFFFFFFFF, 0x00000001),
    (0x00000000, 0x80000000),
    (0x7FFFFFFF, 0x7FFFFFFF),
]
INVALID_SSE_INPUTS = {
    "addps": (
        (math.inf, -math.inf, math.inf, -math.inf),
        (-math.inf, math.inf, -math.inf, math.inf),
    ),
    "subps": (
        (math.inf, -math.inf, math.inf, -math.inf),
        (math.inf, -math.inf, math.inf, -math.inf),
    ),
    "mulps": ((0.0, math.inf, -math.inf, -0.0), (math.inf, 0.0, -0.0, math.inf)),
    "divps": ((0.0, math.inf, -0.0, -math.inf), (0.0, math.inf, -0.0, math.inf)),
    "sqrtps": ((4.0, 4.0, 4.0, 4.0), (-1.0, -0.5, -4.0, -math.inf)),
    "divss": ((0.0, 1.0, 2.0, 3.0), (0.0, 1.0, 2.0, 3.0)),
    "sqrtss": ((4.0, 1.0, 2.0, 3.0), (-2.0, 1.0, 2.0, 3.0)),
}
INVALID_X87_CASES = {
    "invalid_fdiv": (["fdiv qword ptr [eax+16]"], [(0.0, 0.0), (math.inf, math.inf)]),
    "invalid_fmul": (["fmul qword ptr [eax+16]"], [(0.0, math.inf), (-math.inf, 0.0)]),
    "invalid_fsub": (["fsub qword ptr [eax+16]"], [(math.inf, math.inf)]),
    "invalid_fsqrt": (["fsqrt"], [(-1.0, 1.0), (-math.inf, 1.0)]),
}


def invalid_operation_cases():
    out = []
    for name, inputs in INVALID_SSE_INPUTS.items():
        store = "movss dword ptr" if name.endswith("ss") else "movups xmmword ptr"
        asm = [
            "movups xmm0, xmmword ptr [eax]",
            "movups xmm1, xmmword ptr [eax+16]",
            f"{name} xmm0, xmm1",
            f"{store} [eax+40], xmm0",
        ]
        out.append({"name": "invalid_" + name, "asm": asm, "kind": "sse", "inputs": [inputs]})
    for name, (operation, inputs) in INVALID_X87_CASES.items():
        for width in ("dword", "qword"):
            asm = ["fld qword ptr [eax]", *operation, f"fstp {width} ptr [eax+40]"]
            case = {"name": f"{name}_{width}", "asm": asm, "kind": "fpu", "inputs": inputs}
            out.append(case)
    return [{**case, "name": "local/" + case["name"], "tol": 0.0} for case in out]


def local_cases():
    out = [
        {"name": "local/" + name, "asm": asm, "tol": tol, "kind": "fpu", "inputs": X87_PAIRS}
        for name, (asm, tol) in X87_CASES.items()
    ]
    out += [
        {"name": "local/" + name, "asm": asm, "tol": 0.0, "kind": "gpr", "inputs": SPLIT_PAIRS}
        for name, asm in SPLIT_ATOMIC_CASES.items()
    ]
    out += invalid_operation_cases()
    for double_shift in ("shld", "shrd"):
        for count in ("1", "4", "15", "cl"):
            asm = ["mov edx, eax", "mov eax, ecx", f"{double_shift} dx, ax, {count}"]
            name = f"local/{double_shift}_r16_{count}"
            out.append({"name": name, "asm": asm, "tol": 0.0, "kind": "gpr", "inputs": WORD_PAIRS})
    return out


def conformance_snippets():
    sys.path.insert(0, str(REFERENCE))
    with (
        mock.patch("platform.processor", return_value=""),
        mock.patch("builtins.open", side_effect=OSError),
    ):
        from tools.conformance import cases as reference_cases  # noqa: PLC0415
    sources = []
    snippets = []
    for case in [*reference_cases.CASES, *local_cases()]:
        source = "local" if case["name"].startswith("local/") else "conformance"
        name = case["name"] if source == "local" else "conformance/" + case["name"]
        snippet = Snippet(name, source, b"", tol=case["tol"])
        for a, b in case["inputs"]:
            if case["kind"] == "gpr":
                run = Run(f"eax={a:#x} ecx={b:#x}", base_regs(eax=a, ecx=b))
            elif case["kind"] == "fpu":
                patches = [(SCRATCH, struct.pack("<d", a)), (SCRATCH + 16, struct.pack("<d", b))]
                run = Run(f"a={a!r} b={b!r}", base_regs(eax=SCRATCH), patches=patches)
            else:
                patches = [
                    (SCRATCH, struct.pack("<4f", *a)),
                    (SCRATCH + 16, struct.pack("<4f", *b)),
                ]
                run = Run(f"a={a!r} b={b!r}", base_regs(eax=SCRATCH), patches=patches)
            snippet.runs.append(run)
        snippets.append(snippet)
        sources.append([masm_to_llvm(line) for line in case["asm"]])
    return snippets, sources


def reference_fuzz_snippets(seed, count):
    sys.path.insert(0, str(REFERENCE))
    from tools.diff.fuzz import make_case  # noqa: PLC0415

    return [case_snippet(make_case(seed + i, 16).data, "reference-fuzz") for i in range(count)]


def wide_fuzz_snippets(seed, count):
    snippets = []
    sources = []
    for case in fuzz_wide.cases(seed, count, DATA):
        snippet = Snippet("wide-fuzz/" + case["name"], "wide-fuzz", b"")
        for i, state in enumerate(case["runs"]):
            regs = {name: state["regs"][name] for name in REGS}
            snippet.runs.append(
                Run(
                    f"state {i}", regs, state["flags"], state["fill"], [], state["xmm"], state["mm"]
                )
            )
        snippets.append(snippet)
        sources.append(case["asm"])
    return snippets, sources


def case_snippet(data, source):
    extra = data.get("oracle", {})
    state = data["state"]
    run = Run(
        "state of the case",
        {name: int(state[name]) & 0xFFFFFFFF for name in REGS},
        flags=int(state["eflags"]) & MODELLED_EFLAGS,
        fill=extra.get("fill", 0),
        xmm=[int(v, 16) for v in extra.get("xmm", ["0"] * 8)],
        mm=[int(v, 16) for v in extra.get("mm", ["0"] * 8)],
        fcw=extra.get("fcw", 0x027F),
    )
    for block in data["memory"]:
        blob = bytes.fromhex(block["data"])
        if run.fill or any(blob):
            run.patches.append((int(block["address"]), blob))
    snippet = Snippet(
        f"{source}/{data['name']}", source, bytes.fromhex(data["code"]), tol=extra.get("tol", 0.0)
    )
    snippet.runs.append(run)
    return snippet


def case_json(snippet, run):
    eflags = 0x202 | run.flags
    return {
        "name": snippet.name.split("/", 1)[-1],
        "code": snippet.code.hex(),
        "entry_eip": TEXT,
        "stop": {"instructions": len(snippet.insns)},
        "state": {**{name: run.regs[name] for name in REGS}, "eflags": eflags},
        "memory": [{"address": address, "data": data.hex()} for address, data in run.patches],
        "calls": [],
        "oracle": {
            "fill": run.fill,
            "xmm": [f"{v:x}" for v in run.xmm],
            "mm": [f"{v:x}" for v in run.mm],
            "fcw": run.fcw,
            "tol": snippet.tol,
        },
    }


def build_xbe(snippets):
    text = bytearray()
    for snippet in snippets:
        snippet.va = TEXT + len(text)
        end = snippet.va + len(snippet.code)
        text += snippet.code + b"\xe9" + struct.pack("<i", STOP - (end + 5))
        text += b"\xcc" * (-len(text) % 16)
    header = bytearray(0x1000)
    header[0:4] = b"XBEH"
    certificate = IMAGE_BASE + 0x200
    section_headers = IMAGE_BASE + 0x400
    section_name = IMAGE_BASE + 0x600
    kernel_thunk = IMAGE_BASE + 0x800
    image_size = 0x1000 + len(text)
    struct.pack_into("<3I", header, 0x104, IMAGE_BASE, 0x1000, image_size)
    struct.pack_into("<I", header, 0x110, 0x178)
    struct.pack_into("<3I", header, 0x118, certificate, 1, section_headers)
    struct.pack_into("<I", header, 0x128, TEXT ^ 0xA8FC57AB)
    struct.pack_into("<I", header, 0x158, kernel_thunk ^ 0x5B6D40B6)
    struct.pack_into("<I", header, 0x200, 0x1D0)
    struct.pack_into("<I", header, 0x208, 0x0AC1E000)
    struct.pack_into("<6I", header, 0x400, 6, TEXT, len(text), 0x1000, len(text), section_name)
    header[0x600:0x606] = b".text\0"
    return bytes(header) + bytes(text)


HOST_PLATFORMS = {"amd64": "x86-64", "x86_64": "x86-64", "arm64": "arm64", "aarch64": "arm64"}


def host_platform():
    machine = platform.machine().lower()
    return HOST_PLATFORMS.get(machine, machine)


def host_arch_flags():
    return ["-march=x86-64-v2"] if host_platform() == "x86-64" else ["-ffp-contract=off"]


def build_recompiler(work):
    build = work / "host-tools"
    if not (build / "CMakeCache.txt").exists():
        compilers = ["-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]
        source = str(REPO / "cmake" / "host-tools")
        sh(
            [
                "cmake",
                "-S",
                source,
                "-B",
                str(build),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                *compilers,
            ]
        )
    sh(["cmake", "--build", str(build), "--target", "xbe_recomp"])
    return build / ("xbe_recomp.exe" if os.name == "nt" else "xbe_recomp")


def recompile_and_build(tools, work, snippets, jobs):
    stage = work / "stage"
    shutil.rmtree(stage, ignore_errors=True)
    (stage / "config").mkdir(parents=True)
    generated = stage / "generated"
    xbe = build_xbe(snippets)
    (stage / "oracle.xbe").write_bytes(xbe)
    functions = "\n".join(f'"{snippet.va:#x}" = ""' for snippet in snippets)
    config = (
        '[xbe]\npath = "oracle.xbe"\nlibrary = "oracle.dll"\nout = "generated"\n'
        'code_sections = [".text"]\n'
        f"gap_fill = false\npointer_seeds = false\npartitions = {jobs}\n\n"
        f"[functions]\n{functions}\n"
    )
    (stage / "config" / "oracle.toml").write_text(config, encoding="ascii")
    sh(
        [
            str(tools["recomp"]),
            str(stage / "config" / "oracle.toml"),
            str(stage / "oracle.xbe"),
            str(generated),
        ]
    )
    weak = (
        'X86_WEAK_FUNC(name,impl)=extern "C" void name(X86Context& __restrict ctx, uint8_t* base) '
        "{ impl(ctx, base); }"
    )
    flags = ["-std=c++20", "-O2", "-fno-strict-aliasing", "-DNDEBUG", *host_arch_flags()]
    flags += ["-I", str(REPO / "runtime"), "-I", str(generated), "-D" + weak]
    sources = [*sorted(generated.glob("*.cpp")), HERE / "host.cpp"]

    def compile_one(source):
        obj = stage / (source.name + ".o")
        warnings = ["-Wall", "-Wextra"] if source.parent == HERE else ["-w"]
        sh([tools["clangxx"], *flags, *warnings, "-c", str(source), "-o", str(obj)])
        return obj

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    host = stage / ("host.exe" if os.name == "nt" else "host")
    static = ["-static"] if os.name == "nt" else []
    sh([tools["clangxx"], *map(str, objects), *static, "-o", str(host)])
    stats = (generated / "x86_recomp_stats.txt").read_text(encoding="utf-8")
    return host, xbe, stats


def hex_words(values):
    return " ".join(f"{v:X}" for v in values)


def host_flags(run):
    return sum(((run.flags >> bit) & 1) << HOST_FLAG_BIT[name] for name, bit in EFLAGS_BIT.items())


def write_runs_file(path, xbe, snippets):
    image_size = (len(xbe) + 0x3FFF) & ~0x3FFF
    lines = [f"M {IMAGE_BASE:X} {image_size:X}", f"I {IMAGE_BASE:X} {xbe.hex()}"]
    lines += [f"M {DATA:X} {DATA_SIZE:X}", f"D {DATA:X} {DATA_SIZE:X}", f"S {STOP:X}"]
    fills = sorted({run.fill for snippet in snippets for run in snippet.runs})
    for seed in fills:
        patches = "".join(f" {address:X} {data.hex()}" for address, data in fill_patches(seed))
        lines.append(f"F {seed:X} {seed:X}{patches}")
    order = []
    for snippet in snippets:
        for run in snippet.runs:
            xmm = [(value >> (32 * lane)) & 0xFFFFFFFF for value in run.xmm for lane in range(4)]
            patches = " ".join(f"{address:X} {data.hex()}" for address, data in run.patches)
            regs = hex_words(run.regs[name] for name in REGS)
            head = f"R {len(order):X} {snippet.va:X} {run.fill:X} {regs} {host_flags(run):X}"
            vectors = f"{run.fcw:X} {hex_words(run.mm)} {hex_words(xmm)}"
            lines.append(f"{head} {vectors} {len(run.patches):X} {patches}".rstrip())
            order.append((snippet, run))
    path.write_text("\n".join(lines) + "\n", encoding="ascii")
    return order


def parse_host_line(line, snippet):
    t = line.split()
    state = State(status=t[1])
    if state.status.startswith("trap:"):
        _, va, what = state.status.split(":", 2)
        state.fault_offset = int(va, 16) - snippet.va
        state.status = "unimplemented" if what.startswith("unimplemented") else "trap:" + what
        return state
    v = [int(x, 16) for x in t[2:62]]
    state.regs = dict(zip(REGS, v[0:8], strict=True))
    state.flags = {name: (v[8] >> bit) & 1 for name, bit in HOST_FLAG_BIT.items()}
    state.top = v[9]
    state.condition = v[10] & 0x4500
    state.st = v[12:20]
    state.mm = v[20:28]
    state.xmm = [sum(v[28 + i * 4 + lane] << (32 * lane) for lane in range(4)) for i in range(8)]
    for item in t[62:]:
        address, value = item.split(":")
        state.dirty[int(address, 16)] = int(value, 16)
    return state


def run_host(host, runs_path, order):
    done = 0
    while done < len(order):
        process = subprocess.Popen(
            [str(host), str(runs_path), str(done)], stdout=subprocess.PIPE, text=True
        )
        hung = False
        try:
            output, _ = process.communicate(timeout=300)
        except subprocess.TimeoutExpired:
            process.kill()
            output, _ = process.communicate()
            hung = True
        lines = output.splitlines()
        if lines and not output.endswith("\n"):
            lines.pop()
        for line in lines:
            snippet, run = order[done]
            run.got = parse_host_line(line, snippet)
            done += 1
        if done < len(order) and (hung or process.returncode != 0):
            snippet, run = order[done]
            run.got = State(status="hang" if hung else "crash")
            done += 1
        elif done < len(order):
            die(f"the host stopped after {done} of {len(order)} runs with exit code 0")


def is_nan64(bits):
    return (bits >> 52) & 0x7FF == 0x7FF and bits & ((1 << 52) - 1) != 0


def is_nan32(bits):
    return (bits >> 23) & 0xFF == 0xFF and bits & ((1 << 23) - 1) != 0


def same_double(a, b, tol):
    if a == b or (is_nan64(a) and is_nan64(b)):
        return True
    if not tol:
        return False
    (x,) = struct.unpack("<d", struct.pack("<Q", a))
    (y,) = struct.unpack("<d", struct.pack("<Q", b))
    if math.isnan(x) or math.isnan(y) or math.isinf(x) or math.isinf(y):
        return False
    return abs(x - y) <= tol * max(abs(x), abs(y))


def same_xmm(a, b):
    for lane in range(4):
        x = (a >> (32 * lane)) & 0xFFFFFFFF
        y = (b >> (32 * lane)) & 0xFFFFFFFF
        if x != y and not (is_nan32(x) and is_nan32(y)):
            return False
    return True


def differences(snippet, run):
    expect, got = run.expect, run.got
    if got.status != "ok" and not got.status.startswith("trap:"):
        return [got.status]
    if expect.status == "divide-error":
        same = got.status == "trap:divide_error" and got.fault_offset == expect.fault_offset
        return [] if same else ["divide-error"]
    if got.status != "ok":
        return ["trap"]
    out = [name for name in REGS if expect.regs[name] != got.regs[name]]
    out += [
        flag
        for flag in ARITHMETIC_FLAGS
        if flag in expect.defined and expect.flags[flag] != got.flags[flag]
    ]
    if expect.flags["df"] != got.flags["df"]:
        out.append("df")
    if not snippet.uses_mmx:
        if expect.top != got.top:
            out.append("x87.top")
        elif any(
            e is not None and not same_double(e, g, snippet.tol)
            for e, g in zip(expect.st, got.st, strict=True)
        ):
            out.append("x87.st")
        if (expect.condition ^ got.condition) & expect.condition_defined:
            out.append("x87.condition")
    if not snippet.uses_x87 and expect.mm != got.mm:
        out.append("mm")
    if any(not same_xmm(e, g) for e, g in zip(expect.xmm, got.xmm, strict=True)):
        out.append("xmm")
    if expect.dirty != got.dirty:
        out.append("mem")
    return out


def settle_with_oracle(oracle, snippets):
    kept = []
    dropped = {"fault": 0, "timeout": 0, "undefined-flag": 0}
    for snippet in snippets:
        decode_snippet(snippet)
        truncates = snippet.source.endswith("fuzz")
        while True:
            cut = None
            for run in snippet.runs:
                run.expect = oracle.run(snippet, run)
                if run.expect.status in ("fault", "undefined-flag") and truncates:
                    cut = (
                        run.expect.fault_offset
                        if cut is None
                        else min(cut, run.expect.fault_offset)
                    )
            if cut is None:
                break
            snippet.code = snippet.code[:cut] + b"\x90" * (len(snippet.code) - cut)
            decode_snippet(snippet)
        runs = []
        for run in snippet.runs:
            if run.expect.status in dropped:
                dropped[run.expect.status] += 1
            else:
                runs.append(run)
        snippet.runs = runs
        if runs and any(insn.mnemonic != "nop" for insn in snippet.insns):
            kept.append(snippet)
    return kept, dropped


def execute(tools, work, snippets, jobs):
    host, xbe, stats = recompile_and_build(tools, work, snippets, jobs)
    order = write_runs_file(work / "stage" / "runs.txt", xbe, snippets)
    run_host(host, work / "stage" / "runs.txt", order)
    return stats


def prefix_snippets(snippet, run):
    out = []
    for count in range(1, len(snippet.insns)):
        if snippet.insns[count - 1].mnemonic in COPIES_OF_UNCOMPARED_STATE:
            continue
        cut = snippet.insns[count].address
        code = snippet.code[:cut] + b"\x90" * (len(snippet.code) - cut)
        prefix = Snippet(f"{snippet.name}#{count}", "prefix", code, tol=snippet.tol)
        prefix.runs.append(
            Run(run.label, run.regs, run.flags, run.fill, run.patches, run.xmm, run.mm, run.fcw)
        )
        out.append((count, prefix))
    return out


@dataclass
class Mismatch:
    snippet: Snippet
    run: Run
    fields: list
    insn_index: int = -1
    in_sequence: bool = False
    evidence: Run | None = None

    def form_keys(self):
        form = instruction_form(self.snippet.insns[self.insn_index])
        return [f"{form}:{name}" for name in self.fields]


def localize(tools, work, oracle, mismatches, jobs):
    prefixes = []
    owners = []
    for mismatch in mismatches:
        real = [i for i, insn in enumerate(mismatch.snippet.insns) if insn.mnemonic != "nop"]
        mismatch.insn_index = real[-1]
        if mismatch.run.got.fault_offset >= 0:
            at = [
                i
                for i, insn in enumerate(mismatch.snippet.insns)
                if insn.address == mismatch.run.got.fault_offset
            ]
            if at:
                mismatch.insn_index = at[0]
                continue
        if len(real) < 2:
            continue
        group = prefix_snippets(mismatch.snippet, mismatch.run)
        prefixes += [prefix for _, prefix in group]
        owners.append((mismatch, group))
    if not prefixes:
        return
    prefixes, _ = settle_with_oracle(oracle, prefixes)
    alive = set(map(id, prefixes))
    execute(tools, work / "localize", prefixes, jobs)
    for mismatch, group in owners:
        mismatch.in_sequence = True
        for count, prefix in group:
            if id(prefix) not in alive or not prefix.runs:
                continue
            fields = differences(prefix, prefix.runs[0])
            if fields:
                mismatch.insn_index = count - 1
                mismatch.fields = fields
                mismatch.evidence = prefix.runs[0]
                mismatch.in_sequence = False
                break


def describe(mismatch):
    snippet, run = mismatch.snippet, mismatch.run
    lines = [f"  {snippet.name}  [{run.label}]"]
    for i, insn in enumerate(snippet.insns):
        if insn.mnemonic == "nop" and i != mismatch.insn_index:
            continue
        mark = ">>" if i == mismatch.insn_index else "  "
        lines.append(f"    {mark} {insn.mnemonic} {insn.op_str}".rstrip())
    shown = mismatch.evidence or run
    expect, got = shown.expect, shown.got
    for name in mismatch.fields:
        if name in REGS:
            lines.append(
                f"    {name}: oracle {expect.regs[name]:#010x}, recomp {got.regs[name]:#010x}"
            )
        elif name in EFLAGS_BIT:
            lines.append(f"    {name}: oracle {expect.flags[name]}, recomp {got.flags[name]}")
        elif name == "x87.top":
            lines.append(f"    x87 top: oracle {expect.top}, recomp {got.top}")
        elif name == "x87.condition":
            lines.append(
                f"    x87 C3 C2 C0: oracle {expect.condition:#06x}, recomp {got.condition:#06x}"
            )
        elif name == "x87.st":
            pairs = [
                f"st{i} {e:#018x}/{g:#018x}"
                for i, (e, g) in enumerate(zip(expect.st, got.st, strict=True))
                if e is not None
            ]
            lines.append("    x87 oracle/recomp: " + ", ".join(pairs))
        elif name == "xmm":
            pairs = [
                f"xmm{i} {e:#034x}/{g:#034x}"
                for i, (e, g) in enumerate(zip(expect.xmm, got.xmm, strict=True))
                if e != g
            ]
            lines.append("    oracle/recomp: " + ", ".join(pairs))
        elif name == "mm":
            pairs = [
                f"mm{i} {e:#018x}/{g:#018x}"
                for i, (e, g) in enumerate(zip(expect.mm, got.mm, strict=True))
                if e != g
            ]
            lines.append("    oracle/recomp: " + ", ".join(pairs))
        elif name == "mem":
            addresses = sorted(set(expect.dirty) | set(got.dirty))
            differ = [a for a in addresses if expect.dirty.get(a) != got.dirty.get(a)][:8]
            pairs = [f"[{a:#x}] {expect.dirty.get(a, '-')}/{got.dirty.get(a, '-')}" for a in differ]
            lines.append("    memory oracle/recomp: " + ", ".join(pairs))
        else:
            lines.append(f"    recomp: {got.status}, oracle: {expect.status}")
    if mismatch.in_sequence:
        lines.append("    no shorter prefix of the sequence differs")
    return "\n".join(lines)


def load_known():
    with (HERE / "known_mismatches.toml").open("rb") as stream:
        data = tomllib.load(stream)
    wrong_runs = set()
    wrong_flags = {}
    for entry in data.get("oracle_defect", []):
        wrong_runs |= set(entry.get("runs", []))
        for mnemonic in entry.get("instructions", []):
            wrong_flags.setdefault(mnemonic, set()).update(entry["flags"])
    host = host_platform()
    known = []
    platforms = sorted(set(HOST_PLATFORMS.values()))
    for entry in data.get("known", []):
        only_on = entry.get("platform")
        if only_on is not None and only_on not in platforms:
            die(
                f"known #{entry['issue']} names the platform {only_on!r}: "
                f"the platforms are {' and '.join(platforms)}"
            )
        if only_on in (None, host):
            known.append(entry)
    return known, wrong_runs, wrong_flags


def differs_in_sign_bits_only(mismatch, field_name):
    shown = mismatch.evidence or mismatch.run
    expect, got = shown.expect, shown.got
    if field_name == "xmm":
        return all(
            ((e ^ g) >> (32 * lane)) & 0xFFFFFFFF in (0, 0x80000000)
            for e, g in zip(expect.xmm, got.xmm, strict=True)
            for lane in range(4)
        )
    if field_name == "mem":
        return expect.dirty.keys() == got.dirty.keys() and all(
            value ^ got.dirty[address] in (0, 0x80) for address, value in expect.dirty.items()
        )
    return False


def known_entry(known, key, mismatch):
    for entry in known:
        names = entry.get("snippets")
        if names and not any(
            fnmatch.fnmatchcase(mismatch.snippet.name, pattern) for pattern in names
        ):
            continue
        field_name = key.rsplit(":", 1)[1]
        if entry.get("sign_bits_only") and not differs_in_sign_bits_only(mismatch, field_name):
            continue
        if any(fnmatch.fnmatchcase(key, pattern) for pattern in entry["keys"]):
            return entry
    return None


def print_examples(by_key, title, show):
    for key in sorted(by_key):
        group = by_key[key]
        print(f"{title} {key}: {len(group)} runs")
        seen = set()
        for mismatch in group:
            if id(mismatch.snippet) not in seen and len(seen) < show:
                seen.add(id(mismatch.snippet))
                print(describe(mismatch))


def find_tools(args, work):
    for tool in ("clang", "clang++"):
        if not shutil.which(tool):
            die(f"{tool} is not on PATH")
    tools = {"clang": shutil.which("clang"), "clangxx": shutil.which("clang++")}
    if args.recomp:
        tools["recomp"] = Path(args.recomp).resolve()
    else:
        for tool in ("cmake", "ninja"):
            if not shutil.which(tool):
                die(f"{tool} is not on PATH: it builds xbe_recomp (or pass --recomp)")
        tools["recomp"] = build_recompiler(work)
    return tools


def main():
    parser = argparse.ArgumentParser(
        description="Checks xbe_recomp's x86 translation against Unicorn: the conformance cases "
        "of sp00nznet/xboxrecomp, their fixed-seed fuzz cases, this folder's own cases and a wide "
        "fixed-seed fuzz run. Exits 0 when every mismatch is listed in known_mismatches.toml."
    )
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument(
        "--reference-cases", type=int, default=200, help="cases from the sp00nznet generator"
    )
    parser.add_argument(
        "--wide-cases", type=int, default=3000, help="cases from the wide generator"
    )
    parser.add_argument("--only", help="run only the snippets whose name holds this text")
    parser.add_argument(
        "--case", action="append", default=[], help="run only this case.json (repeatable)"
    )
    parser.add_argument("--recomp", help="an xbe_recomp to test (default: build this checkout's)")
    parser.add_argument("--work", default=str(REPO / "out" / "x86_oracle"))
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 4, 16))
    parser.add_argument(
        "--show", type=int, default=2, help="examples to print for each mismatch key"
    )
    args = parser.parse_args()

    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    tools = find_tools(args, work)

    skipped = []
    if args.case:
        snippets = [
            case_snippet(json.loads(Path(path).read_text(encoding="utf-8")), "case")
            for path in args.case
        ]
    else:
        snippets, sources = conformance_snippets()
        wide, wide_sources = wide_fuzz_snippets(args.seed, args.wide_cases)
        codes = assemble(tools["clang"], work, sources + wide_sources)
        for snippet, code in zip(snippets + wide, codes, strict=True):
            snippet.code = code
        snippets += reference_fuzz_snippets(args.seed, args.reference_cases) + wide
    if args.only:
        snippets = [snippet for snippet in snippets if args.only in snippet.name]

    known, oracle_is_wrong, unicorn_wrong_flags = load_known()
    oracle = Oracle(unicorn_wrong_flags)
    for snippet in snippets:
        decode_snippet(snippet)
    not_xbox = [s for s in snippets if any("sse2" in instruction_groups(insn) for insn in s.insns)]
    if not_xbox:
        skipped.append(
            f"{len(not_xbox)} snippets with SSE2 instructions, which the Xbox CPU does not have"
        )
        snippets = [s for s in snippets if s not in not_xbox]
    snippets, dropped = settle_with_oracle(oracle, snippets)
    for reason, count in dropped.items():
        if count:
            skipped.append(f"{count} runs where the oracle stopped: {reason}")
    unreliable = 0
    for snippet in snippets:
        reliable = [
            run for run in snippet.runs if f"{snippet.name} [{run.label}]" not in oracle_is_wrong
        ]
        unreliable += len(snippet.runs) - len(reliable)
        snippet.runs = reliable
    snippets = [snippet for snippet in snippets if snippet.runs]
    if unreliable:
        skipped.append(
            f"{unreliable} runs where Unicorn is wrong (oracle_defect in known_mismatches.toml)"
        )
    forms = set(oracle.forms)
    if not snippets:
        die("no snippet is left to run")

    stats = execute(tools, work, snippets, args.jobs)
    mismatches = []
    total = 0
    by_source = {}
    for snippet in snippets:
        by_source[snippet.source] = by_source.get(snippet.source, 0) + len(snippet.runs)
        for run in snippet.runs:
            total += 1
            fields = differences(snippet, run)
            if fields:
                mismatches.append(Mismatch(snippet, run, fields))
    localize(tools, work, oracle, mismatches, args.jobs)

    by_key = {}
    new = {}
    hits = {}
    for mismatch in mismatches:
        for key in mismatch.form_keys():
            by_key.setdefault(key, []).append(mismatch)
            entry = known_entry(known, key, mismatch)
            if entry:
                hits.setdefault(id(entry), {}).setdefault(key, []).append(mismatch)
            else:
                new.setdefault(key, []).append(mismatch)

    failures = work / "failures"
    shutil.rmtree(failures, ignore_errors=True)
    report = {"runs": total, "forms": sorted(forms), "mismatches": {}}
    for key, group in sorted(by_key.items()):
        report["mismatches"][key] = len(group)
        folder = failures / re.sub(r"[^A-Za-z0-9_.-]+", "_", key)
        folder.mkdir(parents=True, exist_ok=True)
        for i, mismatch in enumerate(group[: args.show]):
            path = folder / f"{i}.json"
            path.write_text(
                json.dumps(case_json(mismatch.snippet, mismatch.run), indent=2) + "\n",
                encoding="utf-8",
            )
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    sources = ", ".join(f"{name} {count}" for name, count in sorted(by_source.items()))
    print(f"x86 oracle: {len(snippets)} snippets, {total} runs ({sources})")
    classes = {"x87": 0, "mmx": 0, "sse": 0, "integer": 0}
    for name in forms:
        first = name.split()[0]
        kind = (
            "mmx"
            if " mm" in name or ",mm" in name or first == "emms"
            else "sse"
            if "xmm" in name
            else None
        )
        kind = kind or ("x87" if first.startswith("f") else "integer")
        classes[kind] += 1
    print(
        f"instruction forms exercised: {len(forms)} ("
        + ", ".join(f"{k} {v}" for k, v in classes.items())
        + ")"
    )
    print("recompiler: " + ", ".join(stats.split("\n")[:2]))
    for line in skipped:
        print("skipped: " + line)
    narrowed = bool(args.case or args.only)
    for entry in known:
        keys = hits.get(id(entry))
        if keys:
            runs = len({id(m.run) for group in keys.values() for m in group})
            print(f"known #{entry['issue']} ({entry['summary']}): {runs} runs, {len(keys)} keys")
            if narrowed:
                print_examples(keys, f"known #{entry['issue']}", args.show)
        elif not narrowed:
            fixed = "If it is fixed, remove it from known_mismatches.toml"
            print(f"note: known #{entry['issue']} did not occur. {fixed}")
    print_examples(new, "NEW MISMATCH", args.show)
    if new:
        print(f"FAIL: {len(new)} mismatch keys are not in known_mismatches.toml.")
        print(f"Cases are in {failures}")
        return 1
    print(f"PASS: {total} runs, {len(mismatches)} of them mismatch and all are known")
    return 0


if __name__ == "__main__":
    sys.exit(main())
