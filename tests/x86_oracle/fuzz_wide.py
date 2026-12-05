import math
import random
import struct

R32 = ("eax", "ebx", "ecx", "edx")
R16 = ("ax", "bx", "cx", "dx")
R8 = ("al", "bl", "cl", "dl", "ah", "bh", "ch", "dh")
REG = {8: R8, 16: R16, 32: R32}
SOURCES32 = (*R32, "esi", "edi", "ebp")
SIZE = {8: "byte", 16: "word", 32: "dword", 64: "qword", 80: "tbyte", 128: "xmmword"}
CONDITIONS = (
    "o",
    "no",
    "b",
    "ae",
    "e",
    "ne",
    "be",
    "a",
    "s",
    "ns",
    "p",
    "np",
    "l",
    "ge",
    "le",
    "g",
)
EDGES = (
    0,
    1,
    2,
    0x7F,
    0x80,
    0xFF,
    0x100,
    0x7FFF,
    0x8000,
    0xFFFF,
    0x10000,
    0x7FFFFFFF,
    0x80000000,
    0xFFFFFFFF,
)
EDGES += (0x12345678, 0xFFFFFFFE, 0x55555555, 0xAAAAAAAA)
SHIFT_COUNTS = (0, 1, 1, 1, 2, 3, 4, 7, 8, 9, 15, 16, 17, 24, 31, 32, 33)
ROUNDING_CONTROL_WORDS = (0x027F, 0x067F, 0x0A7F, 0x0E7F)

MEMORY = 0x100
BIT_MEMORY = 0x200
STRING_SOURCE = 0x400
STRING_TARGET = 0x800
F64_TABLE = 0x1000
F32_TABLE = 0x1100
I32_TABLE = 0x1180
I16_TABLE = 0x11C0
I64_TABLE = 0x1200
F80_TABLE = 0x1280
VECTOR_TABLE = 0x1300
CONTROL_WORD = 0x1380
STORE = 0x1400
STACK = 0x3000

F64 = (
    0.0,
    -0.0,
    1.0,
    -1.0,
    0.5,
    -0.5,
    1.5,
    2.5,
    -2.5,
    3.0,
    7.0,
    10.0,
    100.0,
    0.1,
    1 / 3,
    math.pi,
    math.e,
    1e10,
)
F64 += (
    -1e10,
    1e-10,
    65536.0,
    2147483647.0,
    2147483648.0,
    -2147483649.0,
    4294967296.5,
    1e15,
    123456.789,
    -0.001,
)
F64 += (math.inf, -math.inf, math.nan, 32767.5)
F32 = (
    0.0,
    -0.0,
    1.0,
    -1.0,
    0.5,
    -0.5,
    1.5,
    2.5,
    -2.5,
    3.0,
    7.0,
    10.0,
    100.0,
    0.1,
    1 / 3,
    math.pi,
    math.e,
    1e10,
)
F32 += (
    -1e10,
    1e-10,
    65536.0,
    2147483520.0,
    2147483648.0,
    -2147483904.0,
    16777216.0,
    1e15,
    123456.789,
    -0.001,
)
F32 += (math.inf, -math.inf, math.nan, 32767.5)
I32 = (
    0,
    1,
    -1,
    2,
    7,
    100,
    -100,
    0x7FFFFFFF,
    -0x80000000,
    65536,
    12345678,
    -3,
    255,
    256,
    1000000,
    -65537,
)
I16 = (0, 1, -1, 2, 7, 100, -100, 0x7FFF, -0x8000, 255, 256, 1000, -3, 12345, -12345, 10)
I64 = (
    0,
    1,
    -1,
    2**53,
    2**53 + 1,
    -(2**53) - 1,
    2**62 + 12345,
    -(2**63),
    2**63 - 1,
    123456789012345678,
)
I64 += (4294967296, -4294967297, 1000000007, 9007199254740993, 5, -5)
F80 = (1.0, -2.5, 1e10, 0.0, math.pi, math.inf, 65536.5, -0.75)


def extended(value):
    sign = 0x8000 if math.copysign(1.0, value) < 0 else 0
    if math.isinf(value):
        return struct.pack("<QH", 1 << 63, sign | 0x7FFF)
    if value == 0:
        return struct.pack("<QH", 0, sign)
    fraction, exponent = math.frexp(abs(value))
    return struct.pack("<QH", int(fraction * 2**64), sign | (exponent - 1 + 16383))


def table():
    vectors = b"".join(
        struct.pack("<4f", *(F32[(i * 5 + lane * 3) % len(F32)] for lane in range(4)))
        for i in range(8)
    )
    return [
        (F64_TABLE, b"".join(struct.pack("<d", v) for v in F64)),
        (F32_TABLE, b"".join(struct.pack("<f", v) for v in F32)),
        (I32_TABLE, b"".join(struct.pack("<i", v) for v in I32)),
        (I16_TABLE, b"".join(struct.pack("<h", v) for v in I16)),
        (I64_TABLE, b"".join(struct.pack("<q", v) for v in I64)),
        (F80_TABLE, b"".join(extended(v).ljust(16, b"\0") for v in F80)),
        (VECTOR_TABLE, vectors),
    ]


class Case:
    def __init__(self, rng, data):
        self.rng = rng
        self.data = data
        self.lines = []
        self.labels = 0
        self.depth = 0
        self.entered = False

    def pick(self, items):
        return self.rng.choice(items)

    def chance(self, probability):
        return self.rng.random() < probability

    def emit(self, *lines):
        self.lines += lines

    def label(self):
        self.labels += 1
        return f"@l{self.labels}"

    def reg(self, width):
        return self.pick(REG[width])

    def source(self, width):
        return self.pick(SOURCES32) if width == 32 and self.chance(0.3) else self.reg(width)

    def at(self, width, offset):
        return f"{SIZE[width]} ptr [{self.data + offset:#x}]"

    def mem(self, width):
        offset = self.rng.randrange(0x40) * 4
        kind = self.rng.random()
        if kind < 0.5:
            return self.at(width, MEMORY + offset)
        if kind < 0.9:
            return f"{SIZE[width]} ptr [{'esi' if kind < 0.75 else 'edi'}+{offset}]"
        self.emit("movzx edx, dl")
        return f"{SIZE[width]} ptr [esi+edx*{self.pick((1, 2, 4, 8))}+{offset}]"

    def lock(self):
        return "lock " if self.chance(0.15) else ""

    def entry(self, width, base, count, step):
        return self.at(width, base + self.rng.randrange(count) * step)

    def store(self, width):
        return self.at(width, STORE + self.rng.randrange(12) * 16)

    def rm(self, width):
        return self.mem(width) if self.chance(0.35) else self.source(width)

    def imm(self, width):
        value = self.pick(EDGES) if self.chance(0.5) else self.rng.getrandbits(32)
        return f"{value & ((1 << width) - 1):#x}"

    def width(self):
        return self.pick((8, 16, 32))


def alu2(c):
    op = c.pick(("add", "adc", "sub", "sbb", "and", "or", "xor", "cmp", "test"))
    w = c.width()
    form = c.pick(("rr", "ri", "rm", "mr", "mi"))
    if op == "test" and form == "rm":
        form = "mr"
    if form == "rr":
        c.emit(f"{op} {c.reg(w)}, {c.source(w)}")
    elif form == "ri":
        c.emit(f"{op} {c.reg(w)}, {c.imm(w)}")
    elif form == "rm":
        c.emit(f"{op} {c.reg(w)}, {c.mem(w)}")
    elif form == "mr":
        c.emit(f"{'' if op in ('cmp', 'test') else c.lock()}{op} {c.mem(w)}, {c.source(w)}")
    else:
        c.emit(f"{'' if op in ('cmp', 'test') else c.lock()}{op} {c.mem(w)}, {c.imm(w)}")


def alu1(c):
    w = c.width()
    if c.chance(0.3):
        c.emit(f"{c.lock()}{c.pick(('inc', 'dec', 'neg', 'not'))} {c.mem(w)}")
    else:
        c.emit(f"{c.pick(('inc', 'dec', 'neg', 'not'))} {c.reg(w)}")


def moves(c):
    kind = c.rng.randrange(15)
    w = c.width()
    if kind == 12:
        c.emit(f"cmpxchg8b {c.mem(64)}")
    elif kind == 13:
        other = f"prefetchnta {c.mem(8)}"
        c.emit(
            c.pick(
                ("nop", "sfence", other, f"mov {c.reg(32)}, dword ptr fs:[{c.data + MEMORY:#x}]")
            )
        )
    elif kind == 14:
        c.emit(f"mov dword ptr fs:[{c.data + MEMORY + 8:#x}], {c.pick(SOURCES32)}")
    elif kind == 0:
        c.emit(f"mov {c.reg(w)}, {c.rm(w)}")
    elif kind == 1:
        c.emit(f"mov {c.mem(w)}, {c.source(w) if c.chance(0.6) else c.imm(w)}")
    elif kind == 2:
        c.emit(f"mov {c.reg(w)}, {c.imm(w)}")
    elif kind == 3:
        small = c.pick((8, 16))
        wide = 32 if small == 16 else c.pick((16, 32))
        source = c.mem(small) if c.chance(0.4) else c.reg(small)
        c.emit(f"{c.pick(('movzx', 'movsx'))} {c.reg(wide)}, {source}")
    elif kind == 4:
        scale = c.pick((1, 2, 4, 8))
        c.emit(f"lea {c.reg(32)}, [{c.pick(SOURCES32)}+{c.pick(R32)}*{scale}+{c.imm(32)}]")
    elif kind == 5:
        c.emit(f"xchg {c.reg(w)}, {c.mem(w) if c.chance(0.4) else c.reg(w)}")
    elif kind in (6, 7):
        op = "xadd" if kind == 6 else "cmpxchg"
        if c.chance(0.4):
            c.emit(f"{c.lock()}{op} {c.mem(w)}, {c.reg(w)}")
        else:
            c.emit(f"{op} {c.reg(w)}, {c.reg(w)}")
    elif kind == 8:
        c.emit(f"bswap {c.reg(32)}")
    elif kind == 9:
        c.emit(c.pick(("cdq", "cwde", "cbw", "cwd")))
    elif kind == 10:
        c.emit(f"mov ebx, {c.data + MEMORY:#x}", "xlatb")
    else:
        c.emit(f"mov {c.reg(32)}, {c.pick(SOURCES32)}")


def shifts(c):
    op = c.pick(("shl", "shr", "sar", "rol", "ror", "rcl", "rcr"))
    w = c.width()
    target = c.mem(w) if c.chance(0.3) else c.reg(w)
    if c.chance(0.4):
        if c.chance(0.7):
            c.emit(f"mov cl, {c.pick(SHIFT_COUNTS)}")
        c.emit(f"{op} {target}, cl")
    else:
        c.emit(f"{op} {target}, {c.pick(SHIFT_COUNTS)}")


def double_shifts(c):
    w = c.pick((16, 32))
    target = c.mem(w) if c.chance(0.3) else c.reg(w)
    if c.chance(0.4):
        c.emit(
            f"mov cl, {c.pick(SHIFT_COUNTS)}",
            f"{c.pick(('shld', 'shrd'))} {target}, {c.reg(w)}, cl",
        )
    else:
        c.emit(f"{c.pick(('shld', 'shrd'))} {target}, {c.reg(w)}, {c.pick(SHIFT_COUNTS)}")


def multiplies(c):
    kind = c.rng.randrange(3)
    if kind == 0:
        w = c.width()
        c.emit(f"{c.pick(('mul', 'imul'))} {c.rm(w)}")
    elif kind == 1:
        w = c.pick((16, 32))
        c.emit(f"imul {c.reg(w)}, {c.rm(w)}")
    else:
        w = c.pick((16, 32))
        c.emit(f"imul {c.reg(w)}, {c.rm(w)}, {c.imm(c.pick((8, w)))}")


def divides(c):
    op = c.pick(("div", "idiv"))
    w = c.width()
    divisor = {8: ("bl", "bh", "cl", "ch"), 16: ("bx", "cx"), 32: ("ebx", "ecx", "esi", "ebp")}[w]
    target = c.pick(divisor)
    if c.chance(0.7):
        c.emit(f"or {target}, 1")
        if w == 8:
            c.emit("movzx eax, al" if op == "div" else "cbw")
        elif w == 16:
            c.emit("xor edx, edx" if op == "div" else "cwd")
        else:
            c.emit("xor edx, edx" if op == "div" else "cdq")
    if c.chance(0.2):
        c.emit(f"mov {c.at(w, MEMORY)}, {target}", f"{op} {c.at(w, MEMORY)}")
    else:
        c.emit(f"{op} {target}")


def bit_tests(c):
    op = c.pick(("bt", "bts", "btr", "btc"))
    w = c.pick((16, 32))
    kind = c.rng.randrange(4)
    if kind == 0:
        c.emit(f"{op} {c.reg(w)}, {c.reg(w)}")
    elif kind == 1:
        c.emit(f"{op} {c.reg(w)}, {c.rng.randrange(256)}")
    elif kind == 2:
        c.emit(
            f"{'' if op == 'bt' else c.lock()}{op} {c.at(w, BIT_MEMORY)}, {c.rng.randrange(256)}"
        )
    else:
        index = "edx" if w == 32 else "dx"
        c.emit(f"mov edx, {c.rng.randrange(-200, 200)}", f"{op} {c.at(w, BIT_MEMORY)}, {index}")


def bit_scans(c):
    w = c.pick((16, 32))
    c.emit(f"{c.pick(('bsf', 'bsr'))} {c.reg(w)}, {c.rm(w)}")


def consumer(c):
    kind = c.rng.randrange(5)
    cc = c.pick(CONDITIONS)
    if kind == 0:
        c.emit(f"set{cc} {c.mem(8) if c.chance(0.3) else c.reg(8)}")
    elif kind == 1:
        w = c.pick((16, 32))
        c.emit(f"cmov{cc} {c.reg(w)}, {c.rm(w)}")
    elif kind == 2:
        label = c.label()
        c.emit(
            f"j{cc} {label}",
            f"{c.pick(('add', 'xor', 'mov', 'sub'))} {c.reg(32)}, {c.imm(32)}",
            f"{label}:",
        )
    elif kind == 3:
        c.emit(f"{c.pick(('adc', 'sbb'))} {c.reg(32)}, {c.source(32)}")
    else:
        c.emit(f"{c.pick(('rcl', 'rcr'))} {c.reg(32)}, 1")


def compare_then_consume(c):
    w = c.width()
    right = c.pick((c.source(w), c.imm(w), c.mem(w)))
    c.emit(
        f"{c.pick(('cmp', 'test', 'cmp'))} {c.reg(w)}, {right}"
        if "ptr" not in right
        else f"cmp {c.reg(w)}, {right}"
    )
    if c.chance(0.5):
        neutral = c.rng.randrange(5)
        if neutral == 0:
            c.emit(f"mov {c.reg(w)}, {c.source(w)}")
        elif neutral == 1:
            c.emit(f"lea {c.reg(32)}, [{c.pick(R32)}+{c.pick(R32)}]")
        elif neutral == 2:
            c.emit(f"not {c.reg(w)}")
        elif neutral == 3:
            c.emit(f"push {c.reg(32)}", f"pop {c.reg(32)}")
        else:
            c.emit(f"movzx {c.reg(32)}, {c.reg(8)}")
    consumer(c)


def flag_ops(c):
    kind = c.rng.randrange(6)
    if kind == 0:
        c.emit(c.pick(("clc", "stc", "cmc")))
    elif kind == 1:
        c.emit(f"cmp {c.reg(32)}, {c.source(32)}", "lahf", "and ah, 0xc5")
    elif kind == 2:
        c.emit(f"mov ah, {c.rng.getrandbits(8):#x}", "sahf")
    elif kind == 3:
        c.emit(
            f"add {c.reg(32)}, {c.source(32)}",
            "pushfd",
            "and dword ptr [esp], 0xcc5",
            f"pop {c.reg(32)}",
        )
    elif kind == 4:
        c.emit(f"push {(c.rng.getrandbits(12) & 0x8C5) | 2:#x}", "popfd")
    else:
        consumer(c)


def stack_ops(c):
    kind = c.rng.randrange(8)
    if kind == 0:
        c.emit(f"push {c.pick(SOURCES32)}")
    elif kind == 1:
        c.emit(f"push {c.imm(32)}")
    elif kind == 2:
        c.emit(f"push {c.mem(32)}")
    elif kind == 3:
        c.emit(f"pop {c.reg(32)}")
    elif kind == 4:
        c.emit(f"pop {c.mem(32)}")
    elif kind == 5:
        c.emit(f"push {c.reg(16)}", f"pop {c.reg(16)}")
    elif kind == 6:
        c.emit("pushad", f"mov {c.reg(32)}, {c.imm(32)}", "popad")
    elif c.entered:
        c.emit("leave")
        c.entered = False
    else:
        c.emit(f"enter {c.pick((0, 4, 8, 16))}, 0")
        c.entered = True


def string_ops(c):
    suffix = c.pick("bwd")
    op = c.pick(("movs", "stos", "lods", "scas", "cmps"))
    prefix = ""
    if c.chance(0.6):
        prefix = c.pick(("repe ", "repne ")) if op in ("scas", "cmps") else "rep "
        c.emit(f"mov ecx, {c.rng.randrange(6)}")
    backward = c.chance(0.15)
    if backward:
        c.emit("std")
    c.emit(f"{prefix}{op}{suffix}")
    if backward:
        c.emit("cld")


def loops(c):
    kind = c.rng.randrange(3)
    label = c.label()
    target = c.pick(("eax", "ebx", "edx"))
    body = (
        f"{c.pick(('add', 'sub', 'xor', 'adc'))} {target}, {c.pick(('eax', 'ebx', 'edx', 'esi'))}"
    )
    if kind == 0:
        c.emit(f"mov ecx, {c.rng.randrange(1, 5)}", f"{label}:", body, "dec ecx", f"jnz {label}")
    elif kind == 1:
        c.emit(f"mov ecx, {c.rng.randrange(1, 5)}", f"{label}:", body, f"loop {label}")
    else:
        c.emit(f"jecxz {label}", body, f"{label}:")


INTEGER = (
    (10, alu2), (3, alu1), (6, moves), (6, shifts), (2, double_shifts), (3, multiplies),
    (3, divides), (4, bit_tests), (2, bit_scans), (3, consumer), (5, compare_then_consume),
    (3, flag_ops), (3, stack_ops), (3, string_ops), (2, loops),
)  # fmt: skip


def x87_load(c):
    if c.depth >= 8:
        return False
    kind = c.rng.randrange(8)
    if kind == 0:
        c.emit(f"fld {c.entry(32, F32_TABLE, len(F32), 4)}")
    elif kind == 1:
        c.emit(f"fld {c.entry(64, F64_TABLE, len(F64), 8)}")
    elif kind == 2:
        c.emit(f"fild {c.entry(16, I16_TABLE, len(I16), 2)}")
    elif kind == 3:
        c.emit(f"fild {c.entry(32, I32_TABLE, len(I32), 4)}")
    elif kind == 4:
        c.emit(c.pick(("fld1", "fldz")))
    elif kind == 5 and c.depth:
        c.emit(f"fld st({c.rng.randrange(c.depth)})")
    elif kind == 6:
        c.emit(f"fild {c.entry(64, I64_TABLE, len(I64), 8)}", f"fistp {c.store(64)}")
        return True
    else:
        constant = c.pick(("fldpi", "fldl2e", "fldl2t", "fldlg2", "fldln2"))
        loaded = f"fld {c.entry(80, F80_TABLE, len(F80), 16)}"
        if c.chance(0.5):
            c.emit(constant, f"fstp {c.store(64)}")
        else:
            c.emit(loaded, f"fstp {c.store(c.pick((64, 80)))}")
        return True
    c.depth += 1
    return True


def x87_arithmetic(c):
    op = c.pick(("add", "sub", "subr", "mul", "div", "divr"))
    kind = c.rng.randrange(6)
    if kind < 3 and c.depth >= 2:
        i = c.rng.randrange(1, c.depth)
        if kind == 0:
            c.emit(f"f{op} st, st({i})")
        elif kind == 1:
            c.emit(f"f{op} st({i}), st")
        else:
            c.emit(f"f{op}p st({i})")
            c.depth -= 1
    elif kind == 3 and c.depth:
        c.emit(f"f{op} {c.entry(32, F32_TABLE, len(F32), 4)}")
    elif kind == 4 and c.depth:
        c.emit(f"f{op} {c.entry(64, F64_TABLE, len(F64), 8)}")
    elif kind == 5 and c.depth:
        w = c.pick((16, 32))
        table_at, count = (I16_TABLE, len(I16)) if w == 16 else (I32_TABLE, len(I32))
        c.emit(f"fi{op} {c.entry(w, table_at, count, w // 8)}")
    else:
        return False
    return True


def x87_unary(c):
    if not c.depth:
        return False
    kind = c.rng.randrange(6)
    if kind < 4:
        c.emit(("fchs", "fabs", "fsqrt", "frndint")[kind])
    elif kind == 4:
        c.emit(f"fxch st({c.rng.randrange(c.depth)})")
    else:
        c.emit("fabs", "fsqrt")
    return True


def x87_store(c):
    if not c.depth:
        return False
    kind = c.rng.randrange(6)
    if kind == 0:
        c.emit(f"fst {c.store(c.pick((32, 64)))}")
    elif kind == 1:
        c.emit(f"fstp {c.store(c.pick((32, 64, 80)))}")
        c.depth -= 1
    elif kind == 2:
        c.emit(f"fst st({c.rng.randrange(c.depth)})")
    elif kind == 3:
        c.emit(f"fstp st({c.rng.randrange(c.depth)})")
        c.depth -= 1
    elif kind == 4:
        c.emit(f"fist {c.store(c.pick((16, 32)))}")
    else:
        c.emit(f"fistp {c.store(c.pick((16, 32, 64)))}")
        c.depth -= 1
    return True


def x87_compare(c):
    if not c.depth:
        return False
    kind = c.rng.randrange(9)
    status = ("fnstsw ax", "and eax, 0x4500")
    other = c.rng.randrange(c.depth)
    if kind == 0:
        c.emit(f"{c.pick(('fcom', 'fucom'))} st({other})", *status)
    elif kind == 1:
        c.emit(f"{c.pick(('fcomp', 'fucomp'))} st({other})", *status)
        c.depth -= 1
    elif kind == 2 and c.depth >= 2:
        c.emit(c.pick(("fcompp", "fucompp")), *status)
        c.depth -= 2
    elif kind == 3:
        w = c.pick((32, 64))
        table_at, count = (F32_TABLE, len(F32)) if w == 32 else (F64_TABLE, len(F64))
        c.emit(f"fcom {c.entry(w, table_at, count, w // 8)}", *status)
    elif kind == 4:
        c.emit("ftst", *status)
    elif kind == 5:
        c.emit("fxam", "fnstsw ax", "and eax, 0x4700")
    elif kind == 6:
        c.emit(f"ficom {c.entry(32, I32_TABLE, len(I32), 4)}", *status)
    elif kind == 7:
        c.emit(f"{c.pick(('fcomi', 'fucomi'))} st, st({other})")
        consumer(c)
    else:
        c.emit(f"{c.pick(('fcomip', 'fucomip'))} st, st({other})")
        c.depth -= 1
        consumer(c)
    return True


def x87_control(c):
    kind = c.rng.randrange(4)
    word = c.at(16, CONTROL_WORD)
    if kind == 0 and c.depth:
        rounded = c.pick((f"fist {c.store(c.pick((16, 32)))}", "frndint", f"fist {c.store(32)}"))
        c.emit(f"mov {word}, {c.pick(ROUNDING_CONTROL_WORDS):#x}", f"fldcw {word}", rounded)
        c.emit(f"mov {word}, 0x27f", f"fldcw {word}")
    elif kind == 3:
        c.emit(f"mov {word}, 0x7f", f"fldcw {word}")
    elif kind == 1:
        c.emit(f"fnstcw {c.store(16)}")
    elif c.depth >= 2:
        cc = c.pick(("b", "e", "be", "u", "nb", "ne", "nbe", "nu"))
        c.emit(
            f"cmp {c.reg(32)}, {c.source(32)}", f"fcmov{cc} st, st({c.rng.randrange(1, c.depth)})"
        )
    else:
        return False
    return True


X87 = (
    (6, x87_load),
    (6, x87_arithmetic),
    (3, x87_unary),
    (4, x87_store),
    (4, x87_compare),
    (1, x87_control),
)


def xmm(c):
    return f"xmm{c.rng.randrange(8)}"


def vector(c):
    return c.entry(128, VECTOR_TABLE, 8, 16)


def scalar(c):
    return c.entry(32, F32_TABLE, len(F32), 4)


def sse_ops(c):
    kind = c.rng.randrange(15)
    if kind == 14:
        word = c.at(32, CONTROL_WORD)
        c.emit(f"mov {word}, 0x1f80", f"ldmxcsr {word}")
    elif kind == 0:
        c.emit(
            c.pick(
                (
                    f"movaps {xmm(c)}, {xmm(c)}",
                    f"movaps {xmm(c)}, {vector(c)}",
                    f"movaps {c.store(128)}, {xmm(c)}",
                )
            )
        )
    elif kind == 1:
        unaligned = c.at(128, VECTOR_TABLE + 4 * c.rng.randrange(4))
        c.emit(
            c.pick((f"movups {xmm(c)}, {unaligned}", f"movups {c.at(128, STORE + 1)}, {xmm(c)}"))
        )
    elif kind == 2:
        c.emit(
            c.pick(
                (
                    f"movss {xmm(c)}, {xmm(c)}",
                    f"movss {xmm(c)}, {scalar(c)}",
                    f"movss {c.store(32)}, {xmm(c)}",
                )
            )
        )
    elif kind == 3:
        half = c.pick(("movlps", "movhps"))
        c.emit(
            c.pick(
                (
                    f"{half} {xmm(c)}, {c.entry(64, VECTOR_TABLE, 16, 8)}",
                    f"{half} {c.store(64)}, {xmm(c)}",
                )
            )
        )
    elif kind == 4:
        c.emit(f"{c.pick(('movlhps', 'movhlps', 'unpcklps', 'unpckhps'))} {xmm(c)}, {xmm(c)}")
    elif kind in (5, 6):
        op = c.pick(("add", "sub", "mul", "div", "min", "max", "sqrt"))
        if c.chance(0.5):
            c.emit(f"{op}ps {xmm(c)}, {vector(c) if c.chance(0.4) else xmm(c)}")
        else:
            c.emit(f"{op}ss {xmm(c)}, {scalar(c) if c.chance(0.4) else xmm(c)}")
    elif kind == 7:
        op = c.pick(("andps", "andnps", "orps", "xorps"))
        c.emit(f"{op} {xmm(c)}, {vector(c) if c.chance(0.4) else xmm(c)}")
    elif kind == 8:
        if c.chance(0.5):
            c.emit(
                f"cmpps {xmm(c)}, {vector(c) if c.chance(0.4) else xmm(c)}, {c.rng.randrange(8)}"
            )
        else:
            c.emit(
                f"cmpss {xmm(c)}, {scalar(c) if c.chance(0.4) else xmm(c)}, {c.rng.randrange(8)}"
            )
    elif kind == 9:
        c.emit(
            f"shufps {xmm(c)}, {vector(c) if c.chance(0.4) else xmm(c)}, {c.rng.getrandbits(8):#x}"
        )
    elif kind == 10:
        c.emit(
            f"{c.pick(('comiss', 'ucomiss'))} {xmm(c)}, {scalar(c) if c.chance(0.4) else xmm(c)}"
        )
        consumer(c)
    elif kind == 11:
        c.emit(f"cvtsi2ss {xmm(c)}, {c.mem(32) if c.chance(0.4) else c.source(32)}")
    elif kind == 12:
        op = c.pick(("cvtss2si", "cvttss2si"))
        c.emit(f"{op} {c.reg(32)}, {scalar(c) if c.chance(0.4) else xmm(c)}")
    else:
        c.emit(c.pick((f"movmskps {c.reg(32)}, {xmm(c)}", f"movntps {c.store(128)}, {xmm(c)}")))
    return True


MMX_BINARY = (
    "paddb", "paddw", "paddd", "paddsb", "paddsw", "paddusb", "paddusw", "psubb", "psubw", "psubd",
    "psubsb", "psubsw", "psubusb", "psubusw", "pmullw", "pmulhw", "pmaddwd", "pcmpeqb", "pcmpeqw",
    "pcmpeqd", "pcmpgtb", "pcmpgtw", "pcmpgtd", "pand", "pandn", "por", "pxor", "punpcklbw",
    "punpcklwd", "punpckldq", "punpckhbw", "punpckhwd", "punpckhdq", "packsswb", "packssdw",
    "packuswb", "pavgb", "pavgw", "pminub", "pmaxub", "pminsw", "pmaxsw", "pmulhuw", "psadbw",
)  # fmt: skip
MMX_SHIFTS = ("psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad")


def mm(c):
    return f"mm{c.rng.randrange(8)}"


def mmx_ops(c):
    kind = c.rng.randrange(12)
    if kind == 0:
        c.emit(
            c.pick(
                (
                    f"movq {mm(c)}, {mm(c)}",
                    f"movq {mm(c)}, {c.mem(64)}",
                    f"movq {c.store(64)}, {mm(c)}",
                )
            )
        )
    elif kind == 1:
        c.emit(
            c.pick(
                (
                    f"movd {mm(c)}, {c.rm(32)}",
                    f"movd {c.reg(32)}, {mm(c)}",
                    f"movd {c.store(32)}, {mm(c)}",
                )
            )
        )
    elif kind in (2, 3, 4, 5):
        op = c.pick(MMX_BINARY)
        width = 32 if op.startswith("punpckl") else 64
        c.emit(f"{op} {mm(c)}, {c.mem(width) if c.chance(0.3) else mm(c)}")
    elif kind == 6:
        count = c.pick((0, 1, 3, 8, 15, 16, 17, 31, 32, 33, 63, 64, 70))
        c.emit(f"{c.pick(MMX_SHIFTS)} {mm(c)}, {count}")
    elif kind == 7:
        count = mm(c)
        c.emit(f"mov eax, {c.pick((0, 1, 5, 15, 16, 31, 32, 63, 64, 200))}", f"movd {count}, eax")
        c.emit(f"{c.pick(MMX_SHIFTS)} {mm(c)}, {count}")
    elif kind == 8:
        c.emit(
            f"pshufw {mm(c)}, {c.mem(64) if c.chance(0.3) else mm(c)}, {c.rng.getrandbits(8):#x}"
        )
    elif kind == 9:
        extract = f"pextrw {c.reg(32)}, {mm(c)}, {c.rng.randrange(8)}"
        insert = (
            f"pinsrw {mm(c)}, {c.mem(16) if c.chance(0.3) else c.reg(32)}, {c.rng.randrange(8)}"
        )
        c.emit(
            c.pick(
                (
                    extract,
                    insert,
                    f"pmovmskb {c.reg(32)}, {mm(c)}",
                    f"movntq {c.store(64)}, {mm(c)}",
                )
            )
        )
    elif kind == 10:
        to_float = f"cvtpi2ps {xmm(c)}, {c.mem(64) if c.chance(0.3) else mm(c)}"
        floats = c.entry(64, VECTOR_TABLE, 16, 8) if c.chance(0.3) else xmm(c)
        to_int = f"{c.pick(('cvtps2pi', 'cvttps2pi'))} {mm(c)}, {floats}"
        c.emit(c.pick((to_float, to_int)))
    else:
        c.emit("emms")
    return True


FLAVORS = (
    ("integer", 55, ()),
    ("x87", 15, X87),
    ("sse", 15, ((1, sse_ops),)),
    ("mmx", 15, ((1, mmx_ops),)),
)


def weighted(rng, choices):
    return rng.choices([item for _, item in choices], [weight for weight, _ in choices])[0]


def random_value(rng):
    return rng.choice(EDGES) if rng.random() < 0.4 else rng.getrandbits(32)


def random_xmm(rng):
    lanes = b""
    for _ in range(4):
        lanes += (
            struct.pack("<I", rng.getrandbits(32))
            if rng.random() < 0.3
            else struct.pack("<f", rng.choice(F32))
        )
    return int.from_bytes(lanes, "little")


def cases(seed, count, data):
    out = []
    for index in range(count):
        rng = random.Random(seed * 1000003 + index)
        name, _, special = rng.choices(FLAVORS, [weight for _, weight, _ in FLAVORS])[0]
        c = Case(rng, data)
        for _ in range(rng.randrange(1, 11)):
            if special and rng.random() < 0.7:
                while not weighted(rng, special)(c):
                    pass
            else:
                weighted(rng, INTEGER)(c)
        runs = []
        for _ in range(3):
            regs = {reg: random_value(rng) for reg in ("eax", "ebx", "ecx", "edx", "ebp")}
            regs.update(esi=data + STRING_SOURCE, edi=data + STRING_TARGET, esp=data + STACK)
            runs.append({
                "regs": regs,
                "flags": rng.getrandbits(12) & 0x8C5,
                "fill": 1 + rng.randrange(4),
                "xmm": [random_xmm(rng) for _ in range(8)],
                "mm": [rng.getrandbits(64) for _ in range(8)],
            })  # fmt: skip
        out.append({"name": f"{name}-{seed}-{index}", "asm": c.lines, "runs": runs})
    return out
