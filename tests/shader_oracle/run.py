#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import argparse
import concurrent.futures
import fnmatch
import hashlib
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
REFERENCE = HERE / "third_party" / "xboxrecomp" / "src" / "kernel"
DEFAULT_DUMPS = Path.home() / ".local" / "share" / "xbe-shader-oracle" / "dumps"

FLOAT4 = 2
VERTEX_CONSTANTS = 192
W_FLOOR = 5.42101e-20
W_CEILING = 1.84467e19

PIXEL_FIELDS = ("r", "g", "b", "a")
VERTEX_FIELDS = (
    *(f"oPos.{lane}" for lane in "xyzw"),
    *(f"oD0.{lane}" for lane in "rgba"),
    *(f"oD1.{lane}" for lane in "rgba"),
    "oFog.x",
    *(f"oT{stage}.{lane}" for stage in range(4) for lane in "xyzw"),
)
PIXEL_INPUT_NAMES = ("v0", "v1", "fog", "t0", "t1", "t2", "t3")

COMBINER_SOURCES = (0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13)
COMBINER_TARGETS = (0, 4, 5, 8, 9, 10, 11, 12, 13)
FINAL_SOURCES = (*COMBINER_SOURCES, 14, 15)
OUTPUT_MAPPINGS = (0x00, 0x08, 0x10, 0x18, 0x20, 0x30)
MUX_MSB = 0x0100
UNIQUE_C0 = 0x1000
UNIQUE_C1 = 0x10000
TEXTURE_NONE, TEXTURE_2D, TEXTURE_3D, TEXTURE_CUBE = 0, 1, 2, 3
STAGE_CHOICES = (
    (0, TEXTURE_NONE, 3),
    (1, TEXTURE_2D, 8),
    (2, TEXTURE_3D, 1),
    (3, TEXTURE_CUBE, 1),
    (4, TEXTURE_NONE, 1),
)

MAC_OPS = {"mov": 1, "mul": 2, "add": 3, "mad": 4, "dp3": 5, "dph": 6, "dp4": 7, "dst": 8}
MAC_OPS |= {"min": 9, "max": 10, "slt": 11, "sge": 12, "arl": 13}
ILU_OPS = {"mov": 1, "rcp": 2, "rcc": 3, "rsq": 4, "exp": 5, "log": 6, "lit": 7}
MUX_TEMP, MUX_INPUT, MUX_CONSTANT = 1, 2, 3
SWIZZLE_XYZW = 0x1B
OUTPUT_ADDRESSES = (0, 3, 4, 5, 9, 10, 11, 12)
FOG_ADDRESS = 5
FOG_MASK = 8

# The NV_vertex_program1_1 specification clamps RCC to 2^64, written there as 1.84467e+019:
# https://registry.khronos.org/OpenGL/extensions/NV/NV_vertex_program1_1.txt
# A product with a zero is +0 (2.14.1.11):
# https://registry.khronos.org/OpenGL/extensions/NV/NV_vertex_program.txt
PRODUCTS = [("i", " * ")] + [(lane, "*") for lane in "0123"] + [("1", " * ")]
REFERENCE_CORRECTIONS = {
    "nv2a_vsh_interp.c": [
        ("1.884467e19f", "1.84467e19f"),
        *(
            (
                f"a.v[{lane}]{times}b.v[{lane}]",
                f"(a.v[{lane}] == 0 || b.v[{lane}] == 0 ? 0.0f : a.v[{lane}]{times}b.v[{lane}])",
            )
            for lane, times in PRODUCTS
        ),
    ]
}
INPUT_REGISTERS = (0, 1, 2, 3, 4, 9, 10, 11, 12)


def die(message):
    sys.exit(f"shader oracle: {message}")


def sh(command):
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        die(f"command failed with exit code {result.returncode}: {' '.join(map(str, command))}")
    return result.stdout


def float_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def bits_float(word):
    return struct.unpack("<f", struct.pack("<I", word))[0]


def words_line(name, words):
    return f"{name} " + " ".join(f"{word:X}" for word in words)


def weighted(rng, choices):
    return rng.choices([choice[:-1] for choice in choices], [choice[-1] for choice in choices])[0]


def combiner_input(rng, sources, mappings):
    return rng.choice(sources) | rng.choice((0x00, 0x10)) | rng.choice(mappings) << 5


def combiner_inputs(rng):
    return sum(combiner_input(rng, COMBINER_SOURCES, range(8)) << shift for shift in (0, 8, 16, 24))


def combiner_output(rng, alpha, mux):
    flags = rng.choice(OUTPUT_MAPPINGS)
    flags |= rng.choice((0, 0, 0, 4)) if mux else 0
    if not alpha:
        flags |= rng.choice((0, 0, 0, 1, 2, 3))
        flags |= rng.choice((0, 0, 0, 0x40, 0x80, 0xC0))
    total = 0 if flags & 3 and rng.random() < 0.8 else rng.choice(COMBINER_TARGETS)
    return (
        rng.choice(COMBINER_TARGETS) | rng.choice(COMBINER_TARGETS) << 4 | total << 8 | flags << 12
    )


def fuzz_pixel_state(rng):
    count = rng.choice((1, 1, 2, 2, 3, 4, 6, 8))
    control = (
        count | rng.choice((0, MUX_MSB)) | rng.choice((0, UNIQUE_C0)) | rng.choice((0, UNIQUE_C1))
    )
    final = [0, 0]
    if rng.random() < 0.6:
        unsigned = (0, 1)
        abcd = [combiner_input(rng, FINAL_SOURCES, unsigned) for _ in range(4)]
        efg = [combiner_input(rng, COMBINER_SOURCES, unsigned) for _ in range(3)]
        final[0] = abcd[0] << 24 | abcd[1] << 16 | abcd[2] << 8 | abcd[3]
        final[1] = (
            efg[0] << 24 | efg[1] << 16 | efg[2] << 8 | rng.choice((0, 0x20, 0x40, 0x80, 0xE0))
        )
    stages = [weighted(rng, STAGE_CHOICES) for _ in range(4)]

    def mux(stage):
        return bool(control & MUX_MSB) or stage == 0

    textures = [word for _, kind in stages for word in (kind, 0, 0, 0)]
    factors = [float_bits(rng.randrange(256) / 255.0) for _ in range(72)]
    lines = [
        "kind pixel",
        "programmable 1",
        f"count {control:X}",
        words_line("rgb_in", [combiner_inputs(rng) if i < count else 0 for i in range(8)]),
        words_line("a_in", [combiner_inputs(rng) if i < count else 0 for i in range(8)]),
        words_line(
            "rgb_out", [combiner_output(rng, False, mux(i)) if i < count else 0 for i in range(8)]
        ),
        words_line(
            "a_out", [combiner_output(rng, True, mux(i)) if i < count else 0 for i in range(8)]
        ),
        words_line("final", final),
        f"texture_modes {sum(mode << (i * 5) for i, (mode, _) in enumerate(stages)):X}",
        "dot_mapping 0",
        "input_texture 0",
        "compare_mode 0",
        words_line("textures", textures),
        words_line("fixed", [0] * 36),
        words_line("flags", [0] * 6),
        words_line("factors", factors),
        f"specular {int(rng.random() < 0.9)}",
    ]
    return "\n".join(lines) + "\n"


@dataclass
class Operand:
    mux: int
    register: int = 0
    swizzle: int = SWIZZLE_XYZW
    negate: int = 0


def encode_instruction(
    *, mac=0, ilu=0, constant=0, vertex_input=0, a=None, b=None, c=None, mac_mask=0, temp=0,
    ilu_mask=0, out_mask=0, out_address=0, out_from_ilu=0, relative=0, last=0,
):  # fmt: skip
    a = a or Operand(MUX_TEMP)
    b = b or Operand(MUX_TEMP)
    c = c or Operand(MUX_TEMP)
    first = ilu << 25 | mac << 21 | constant << 13 | vertex_input << 9 | a.negate << 8 | a.swizzle
    second = a.register << 28 | a.mux << 26 | b.negate << 25 | b.swizzle << 17 | b.register << 13
    second |= b.mux << 11 | c.negate << 10 | c.swizzle << 2 | c.register >> 2
    third = (c.register & 3) << 30 | c.mux << 28 | mac_mask << 24 | temp << 20 | ilu_mask << 16
    third |= out_mask << 12 | 1 << 11 | out_address << 3 | out_from_ilu << 2 | relative << 1 | last
    return [0, first, second, third]


def fuzz_operand(rng, written, constant_only=False):
    mux = (
        rng.choice((MUX_TEMP, MUX_TEMP, MUX_INPUT, MUX_CONSTANT))
        if written
        else rng.choice((MUX_INPUT, MUX_CONSTANT))
    )
    if constant_only:
        mux = MUX_CONSTANT
    register = rng.choice(sorted(written)) if mux == MUX_TEMP else 0
    swizzle = SWIZZLE_XYZW if rng.random() < 0.6 else rng.randrange(256)
    return Operand(mux, register, swizzle, int(rng.random() < 0.2))


def fuzz_vertex_state(rng):
    regs = sum(1 << reg for reg in INPUT_REGISTERS if reg == 0 or rng.random() < 0.6)
    constants = [
        rng.choice((-1, 1)) * rng.randrange(1, 17) / 8.0 for _ in range(VERTEX_CONSTANTS * 4)
    ]
    one = rng.randrange(16, 176)
    constants[one * 4 : one * 4 + 4] = [1.0, 1.0, 1.0, 1.0]
    program = []
    written = set()
    for _ in range(rng.randrange(3, 14)):
        mac = rng.choice(sorted(MAC_OPS.values())) if rng.random() < 0.8 else 0
        ilu = rng.choice(sorted(ILU_OPS.values())) if not mac or rng.random() < 0.15 else 0
        temp = rng.choice([reg for reg in range(12) if not (mac and ilu and reg == 1)])
        to_output = rng.random() < 0.35 and mac != MAC_OPS["arl"]
        fields = {
            "mac": mac,
            "ilu": ilu,
            "constant": rng.randrange(16, 176),
            "vertex_input": rng.choice(INPUT_REGISTERS),
            "a": fuzz_operand(rng, written),
            "b": fuzz_operand(rng, written),
            "c": fuzz_operand(rng, written, constant_only=bool(ilu)),
            "temp": temp,
        }
        if mac and mac != MAC_OPS["arl"] and not to_output:
            fields["mac_mask"] = rng.randrange(1, 16)
            written.add(temp)
        if ilu and (not mac or rng.random() < 0.5):
            fields["ilu_mask"] = rng.randrange(1, 16)
            written.add(1 if mac else temp)
        if to_output:
            fields["out_address"] = rng.choice(OUTPUT_ADDRESSES)
            fields["out_mask"] = (
                FOG_MASK if fields["out_address"] == FOG_ADDRESS else rng.randrange(1, 16)
            )
            fields["out_from_ilu"] = int(bool(ilu) and (not mac or rng.random() < 0.5))
        program += encode_instruction(**fields)
    source = Operand(MUX_TEMP, rng.choice(sorted(written))) if written else Operand(MUX_INPUT)
    program += encode_instruction(mac=MAC_OPS["mov"], a=source, out_mask=0xE, out_address=0)
    program += encode_instruction(
        mac=MAC_OPS["mov"],
        constant=one,
        a=Operand(MUX_CONSTANT),
        out_mask=0x1,
        out_address=0,
        last=1,
    )
    lines = [
        "kind vertex",
        f"regs {regs:X}",
        "decode 0 0",
        words_line("program", program),
        words_line("constants", [float_bits(value) for value in constants]),
    ]
    for vertex in range(4):
        for reg in INPUT_REGISTERS:
            if regs >> reg & 1:
                values = [rng.randrange(-64, 65) / 64.0 for _ in range(4)]
                data = struct.pack("<4f", *values).hex().upper()
                lines.append(f"input {vertex:X} {reg:X} {FLOAT4:X} {data}")
    return "\n".join(lines) + "\n"


@dataclass
class Case:
    name: str
    path: Path
    kind: str = ""
    seed: str = ""
    lines: list = field(default_factory=list)
    skipped: str = ""
    error: str = ""


@dataclass
class Mismatch:
    case: Case
    index: int
    fields: list
    inputs: list
    ours: list
    reference: list
    keys: list = field(default_factory=list)
    where: str = ""


@dataclass
class Instruction:
    words: list

    def bits(self, word, low, width):
        return self.words[word] >> low & ((1 << width) - 1)

    @property
    def mac(self):
        return self.bits(1, 21, 4)

    @property
    def ilu(self):
        return self.bits(1, 25, 3)

    @property
    def last(self):
        return self.bits(3, 0, 1)

    @property
    def relative(self):
        return self.bits(3, 1, 1)

    def ops(self):
        names = []
        if self.mac:
            names.append(
                "mac "
                + next((name for name, op in MAC_OPS.items() if op == self.mac), str(self.mac))
            )
        if self.ilu:
            names.append(
                "ilu "
                + next((name for name, op in ILU_OPS.items() if op == self.ilu), str(self.ilu))
            )
        reads_constant = MUX_CONSTANT in (
            self.bits(2, 26, 2),
            self.bits(2, 11, 2),
            self.bits(3, 28, 2),
        )
        if self.relative and reads_constant:
            names.append("a0")
        return " + ".join(names) or "nop"

    def output(self):
        mask = self.bits(3, 12, 4)
        from_ilu = self.bits(3, 2, 1)
        runs = self.ilu if from_ilu else self.mac and self.mac != MAC_OPS["arl"]
        if not mask or not self.bits(3, 11, 1) or not runs:
            return None
        return self.bits(3, 3, 8) & 0xF, mask

    def with_last(self, last):
        return Instruction([*self.words[:3], self.words[3] & ~1 | last])


def read_state(path):
    fields = {}
    inputs = []
    for line in path.read_text(encoding="ascii").splitlines():
        name, _, rest = line.partition(" ")
        if name == "input":
            inputs.append(line)
        elif name:
            fields[name] = rest.split()
    return fields, inputs


def state_text(fields, inputs):
    return (
        "\n".join([*(f"{name} {' '.join(tokens)}" for name, tokens in fields.items()), *inputs])
        + "\n"
    )


def program_of(fields):
    words = [int(token, 16) for token in fields["program"]]
    program = []
    for at in range(0, len(words) - 3, 4):
        program.append(Instruction(words[at : at + 4]))
        if program[-1].last:
            break
    return program


def write_fuzz_states(folder, seed, pixel_count, vertex_count):
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    rng = random.Random(seed)
    cases = []
    for kind, count, make in (
        ("pixel", pixel_count, fuzz_pixel_state),
        ("vertex", vertex_count, fuzz_vertex_state),
    ):
        for index in range(count):
            path = folder / f"{kind}_{index:04}.state"
            path.write_text(make(rng), encoding="ascii", newline="\n")
            cases.append(Case(f"fuzz/{path.stem}", path))
    return cases


def states_under(folder, prefix):
    if not folder.is_dir():
        return []
    cases = []
    for path in sorted(folder.rglob("*.state")):
        relative = path.relative_to(folder).with_suffix("")
        cases.append(Case(prefix + relative.as_posix(), path))
    return cases


def collect(captures, dumps, game):
    target = dumps / game
    target.mkdir(parents=True, exist_ok=True)
    found = sorted(
        path for path in captures.rglob("*.state") if (path.parent / "final.bmp").exists()
    )
    if not found:
        die(f"no .state file under {captures}: run the game with the state capture of the README")
    new = 0
    for path in found:
        data = path.read_bytes().replace(b"\r\n", b"\n")
        kind = "pixel" if data.startswith(b"kind pixel") else "vertex"
        name = f"{kind}_{hashlib.sha1(data).hexdigest()[:12]}.state"
        if not (target / name).exists():
            (target / name).write_bytes(data)
            new += 1
    total = len(list(target.glob("*.state")))
    print(f"shader oracle: {len(found)} state files read, {new} new")
    print(f"shader oracle: {total} states of {game} in {target}")


def build_host(work, jobs):
    for tool in ("clang", "clang++"):
        if not shutil.which(tool):
            die(f"{tool} is not on PATH")
    stage = work / "build"
    stage.mkdir(parents=True, exist_ok=True)
    includes = ["-I", str(REPO / "runtime"), "-I", str(REFERENCE)]
    for name, corrections in REFERENCE_CORRECTIONS.items():
        text = (REFERENCE / name).read_text(encoding="utf-8")
        for wrong, right in corrections:
            if wrong not in text:
                die(f"{name} no longer holds {wrong}: remove its entry from REFERENCE_CORRECTIONS")
            text = text.replace(wrong, right)
        (stage / name).write_text(text, encoding="utf-8", newline="\n")
    sources = [
        (REFERENCE / "nv2a_combiner.c", "clang", ["-O2", "-w"]),
        (stage / "nv2a_vsh_interp.c", "clang", ["-O2", "-w"]),
        (REPO / "runtime" / "gpu" / "shaders.cpp", "clang++", ["-std=c++20", "-O2", "-w"]),
        (HERE / "host.cpp", "clang++", ["-std=c++20", "-O2", "-Wall", "-Wextra"]),
    ]

    def compile_one(job):
        source, compiler, flags = job
        obj = stage / (source.name + ".o")
        sh([compiler, *flags, "-ffp-contract=off", *includes, "-c", str(source), "-o", str(obj)])
        return obj

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    host = stage / "host.exe"
    sh(["clang++", *map(str, objects), "-static", "-ld3d11", "-ld3dcompiler", "-o", str(host)])
    return host


def run_host(host, work, cases, seed):
    listing = work / "states.txt"
    listing.write_text("".join(f"{case.path}\n" for case in cases), encoding="utf-8", newline="\n")
    output = sh([str(host), str(listing), str(seed)])
    by_path = {str(case.path): case for case in cases}
    current = None
    for line in output.splitlines():
        head, _, rest = line.partition(" ")
        if head == "state":
            current = by_path[rest]
        elif head == "seed":
            current.seed = rest
        elif head == "skip":
            current.skipped = rest
        elif head == "error":
            current.error = rest
        elif head in ("pixel", "vertex"):
            current.kind = head
            current.lines.append(rest)
    missing = [case.name for case in cases if not (case.lines or case.skipped or case.error)]
    if missing:
        die(f"the host gave no result for {len(missing)} states, first {missing[0]}")


def parse_line(line):
    tokens = line.split()
    marks = {name: tokens.index(name) for name in ("in", "ours", "ref")}
    floats = [
        bits_float(int(token, 16)) if i not in marks.values() and i else 0.0
        for i, token in enumerate(tokens)
    ]
    return (
        int(tokens[0]),
        floats[marks["in"] + 1 : marks["ours"]],
        floats[marks["ours"] + 1 : marks["ref"]],
        floats[marks["ref"] + 1 :],
    )


def close(ours, reference, absolute, relative):
    if math.isnan(ours) or math.isnan(reference):
        return math.isnan(ours) and math.isnan(reference)
    if math.isinf(ours) or math.isinf(reference):
        return ours == reference
    return abs(ours - reference) <= absolute + relative * max(abs(ours), abs(reference))


def clamp_unit(value):
    return min(max(value, 0.0), 1.0)


def expected_w(w):
    if w == 0:
        return 1.0
    return math.copysign(min(max(abs(w), W_FLOOR), W_CEILING), w)


def compare(case, tolerance):
    mismatches = []
    compared = 0
    not_finite = 0
    for line in case.lines:
        index, inputs, ours, reference = parse_line(line)
        if not all(math.isfinite(value) for value in reference):
            not_finite += 1
            continue
        compared += 1
        if case.kind == "pixel":
            names = PIXEL_FIELDS
            ours = [clamp_unit(value) if not math.isnan(value) else value for value in ours]
            wrong = [not close(a, b, tolerance, 0.0) for a, b in zip(ours, reference, strict=True)]
        else:
            names = VERTEX_FIELDS
            reference = [*reference[:3], expected_w(reference[3]), *reference[4:]]
            wrong = [
                not close(a, b, tolerance, tolerance) for a, b in zip(ours, reference, strict=True)
            ]
        fields = [name for name, bad in zip(names, wrong, strict=True) if bad]
        if fields:
            mismatches.append(Mismatch(case, index, fields, inputs, ours, reference))
    return mismatches, compared, not_finite


PROBED_COMBINER_REGISTERS = {
    12: "r0",
    13: "r1",
    4: "v0",
    5: "v1",
    8: "t0",
    9: "t1",
    10: "t2",
    11: "t3",
}
SIGNED_IDENTITY, SIGNED_NEGATE = 6, 7
TEMP_PROBES = 3
OUTPUT_NAMES = {0: "oPos", 3: "oD0", 4: "oD1", 5: "oFog", 9: "oT0", 10: "oT1", 11: "oT2", 12: "oT3"}
MASK_LANES = {8: 0, 4: 1, 2: 2, 1: 3}


def run_variants(host, work, case, variants):
    folder = work / "localize"
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    cases = []
    for name, text in variants:
        path = folder / f"{name}.state"
        path.write_text(text, encoding="ascii", newline="\n")
        cases.append(Case(name, path))
    run_host(host, work, cases, 0)
    for variant in cases:
        variant.kind = case.kind
    return cases


def differing(variant, index, tolerance):
    if variant.error:
        return ["error"]
    for mismatch in compare(variant, tolerance)[0]:
        if mismatch.index == index:
            return mismatch.fields
    return []


def combiner_writer(output, alpha_output, lanes, mux):
    flags = output >> 12
    written_by = []
    if set(lanes) & set("rgb"):
        written_by.append(f"rgb.{mux if flags & 4 else 'dot' if flags & 3 else 'sum'}")
    if "a" in lanes:
        written_by.append(f"alpha.{mux if alpha_output >> 12 & 4 else 'sum'}")
    return written_by


def localize_pixel(host, work, mismatch, tolerance):
    fields, inputs = read_state(mismatch.case.path)
    control = int(fields["count"][0], 16)
    count = min(control & 0xFF, 8)
    seed = ["sample_seed", *mismatch.case.seed.split()]
    variants = []
    for kept in range(count + 1):
        for register, name in PROBED_COMBINER_REGISTERS.items():
            for mapping in (SIGNED_IDENTITY, SIGNED_NEGATE):
                source = register | mapping << 5
                probe = dict(fields)
                probe["count"] = [f"{control & ~0xFF | kept:X}"]
                probe["final"] = [f"{source:X}", f"{(source | 0x10) << 8:X}"]
                probe[seed[0]] = seed[1:]
                variants.append((f"{kept}_{name}_{mapping}", state_text(probe, inputs)))
    results = run_variants(host, work, mismatch.case, variants)
    for kept in range(count + 1):
        wrong = {}
        for variant in results:
            stage, name, _ = variant.name.split("_")
            if int(stage) == kept:
                for lane in differing(variant, mismatch.index, tolerance):
                    wrong.setdefault(name, set()).add(lane)
        if not wrong:
            continue
        registers = ", ".join(
            f"{name}.{''.join(sorted(lanes))}" for name, lanes in sorted(wrong.items())
        )
        if kept == 0:
            return [
                "pixel:texture stages"
            ], f"the registers differ before the first combiner stage: {registers}"
        stage = kept - 1
        mux = "mux_msb" if control & MUX_MSB else "mux_lsb"
        outputs = int(fields["rgb_out"][stage], 16), int(fields["a_out"][stage], 16)
        writers = combiner_writer(*outputs, set().union(*wrong.values()), mux)
        words = " ".join(
            f"{name} {fields[name][stage]}" for name in ("rgb_in", "rgb_out", "a_in", "a_out")
        )
        where = f"first difference after combiner stage {stage} in {registers}"
        where += f" ({words}, count {control:X})"
        return [f"pixel:stage.{writer}" for writer in writers], where
    return [
        "pixel:final combiner"
    ], f"the registers agree after every stage: final {' '.join(fields['final'])}"


def probe_instruction(temp, output, last):
    return Instruction(
        encode_instruction(
            mac=MAC_OPS["mov"],
            a=Operand(MUX_TEMP, temp),
            out_mask=0xF,
            out_address=output,
            last=last,
        )
    )


def unwritten_fields(program, names):
    written = set()
    for instruction in program:
        output = instruction.output()
        if output and output[0] in OUTPUT_NAMES:
            address, mask = output
            if OUTPUT_NAMES[address] == "oFog":
                mask = 8
            written |= {
                (OUTPUT_NAMES[address], lane) for bit, lane in MASK_LANES.items() if mask & bit
            }
    lanes = {"x": 0, "y": 1, "z": 2, "w": 3, "r": 0, "g": 1, "b": 2, "a": 3}
    return [
        name for name in names if (name.split(".")[0], lanes[name.split(".")[1]]) not in written
    ]


def localize_vertex(host, work, mismatch, tolerance):
    fields, inputs = read_state(mismatch.case.path)
    program = program_of(fields)
    keys = [f"vertex:unwritten {name}" for name in unwritten_fields(program, mismatch.fields)]
    variants = []
    for kept in range(1, len(program) + 1):
        prefix = [instruction.with_last(0) for instruction in program[:kept]]
        plain = [*prefix[:-1], prefix[-1].with_last(1)]
        sets = [plain]
        for probe in range(TEMP_PROBES):
            moves = [
                probe_instruction(probe * 4 + lane, 9 + lane, int(lane == 3)) for lane in range(4)
            ]
            sets.append([*prefix, *moves])
        for probe, instructions in enumerate(sets):
            variant = dict(fields)
            variant["program"] = [
                f"{word:X}" for instruction in instructions for word in instruction.words
            ]
            variants.append((f"{kept}_{probe}", state_text(variant, inputs)))
    results = run_variants(host, work, mismatch.case, variants)
    for kept in range(1, len(program) + 1):
        wrong = []
        for variant in results:
            length, probe = map(int, variant.name.split("_"))
            if length != kept:
                continue
            names = differing(variant, mismatch.index, tolerance)
            if probe:
                names = [
                    f"R{(probe - 1) * 4 + int(name[2])}.{name[4]}"
                    for name in names
                    if name.startswith("oT")
                ]
            else:
                names = [
                    name for name in names if name not in unwritten_fields(program[:kept], names)
                ]
            wrong += names
        if not wrong:
            continue
        instruction = program[kept - 1]
        output = instruction.output()
        target = "temp"
        if output and any(not name.startswith("R") for name in wrong):
            address, mask = output
            target = OUTPUT_NAMES.get(address, f"o{address}")
            if target == "oFog":
                target += "." + "".join(
                    lane for bit, lane in zip((8, 4, 2, 1), "xyzw", strict=True) if mask & bit
                )
        words = " ".join(f"{word:08X}" for word in instruction.words)
        where = (
            f"first difference after instruction {kept - 1} ({instruction.ops()}, words {words})"
        )
        where += f" in {', '.join(wrong)}"
        return [*keys, f"vertex:{instruction.ops()} to {target}"], where
    return [*keys, "vertex:not localized"], "every prefix of the program agrees"


def localize(host, work, mismatches, tolerance, limit):
    by_state = {}
    for mismatch in mismatches:
        by_state.setdefault(mismatch.case.name, []).append(mismatch)
    hosted = 0
    for group in by_state.values():
        rest = group
        if group[0].case.kind == "vertex":
            program = program_of(read_state(group[0].case.path)[0])
            rest = []
            for mismatch in group:
                unwritten = unwritten_fields(program, mismatch.fields)
                if len(unwritten) < len(mismatch.fields):
                    rest.append(mismatch)
                    continue
                mismatch.keys = [f"vertex:unwritten {name}" for name in unwritten]
                mismatch.where = "the program does not write these outputs"
        if not rest:
            continue
        hosted += 1
        if hosted > limit:
            keys, where = [f"{rest[0].case.kind}:not localized"], "past the limit of --localize"
        elif rest[0].case.kind == "pixel":
            keys, where = localize_pixel(host, work, rest[0], tolerance)
        else:
            keys, where = localize_vertex(host, work, rest[0], tolerance)
        for mismatch in rest:
            mismatch.keys = keys
            mismatch.where = where


def load_known():
    path = HERE / "known_mismatches.toml"
    if not path.exists():
        return []
    with path.open("rb") as handle:
        return tomllib.load(handle).get("known", [])


def known_entry(known, key, mismatch):
    for entry in known:
        states = entry.get("states")
        if states and not any(
            fnmatch.fnmatchcase(mismatch.case.name, pattern) for pattern in states
        ):
            continue
        if any(fnmatch.fnmatchcase(key, pattern) for pattern in entry["keys"]):
            return entry
    return None


def format_floats(values):
    return " ".join(f"{value:.7g}" for value in values)


def describe(mismatch):
    sample = f"{mismatch.case.name} [{mismatch.case.kind} {mismatch.index}]"
    lines = [f"  {sample} differs in {', '.join(mismatch.fields)}"]
    lines.append(f"    keys: {', '.join(mismatch.keys)}")
    lines.append(f"    {mismatch.where}")
    lines.append(f"    state file: {mismatch.case.path}")
    if mismatch.case.kind == "pixel":
        for i, name in enumerate(PIXEL_INPUT_NAMES):
            lines.append(f"    {name:<4} {format_floats(mismatch.inputs[i * 4 : i * 4 + 4])}")
        lines.append(f"    ours      {format_floats(mismatch.ours)}")
        lines.append(f"    reference {format_floats(mismatch.reference)}")
        return "\n".join(lines)
    for reg in range(16):
        values = mismatch.inputs[reg * 4 : reg * 4 + 4]
        lines.append(f"    v{reg:<3} {format_floats(values)}")
    names = VERTEX_FIELDS
    for name, ours, reference in zip(names, mismatch.ours, mismatch.reference, strict=True):
        mark = "  <-- differs" if name in mismatch.fields else ""
        lines.append(f"    {name:<7} ours {ours:<14.7g} reference {reference:<14.7g}{mark}")
    return "\n".join(lines)


def report_group(title, mismatches, show, patterns=("*",)):
    by_key = {}
    for mismatch in mismatches:
        for key in mismatch.keys:
            if any(fnmatch.fnmatchcase(key, pattern) for pattern in patterns):
                by_key.setdefault(key, set()).add(mismatch.case.name)
    states = {mismatch.case.name for mismatch in mismatches}
    print(f"{title}: {len(mismatches)} samples in {len(states)} states, {len(by_key)} keys")
    for key, names in sorted(by_key.items()):
        print(f"  {key}: {len(names)} states")
    shown = {}
    for mismatch in mismatches:
        seen = shown.setdefault(mismatch.keys[0], set())
        if mismatch.case.name in seen or len(seen) >= show:
            continue
        seen.add(mismatch.case.name)
        print(describe(mismatch))


def main():
    parser = argparse.ArgumentParser(
        description="Compare the HLSL of runtime/gpu/shaders.cpp with two CPU evaluators."
    )
    parser.add_argument(
        "--dumps", type=Path, default=Path(os.environ.get("XBE_SHADER_DUMPS", DEFAULT_DUMPS))
    )
    parser.add_argument("--collect", type=Path, metavar="CAPTURES")
    parser.add_argument("--game", default="game")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--fuzz-pixel", type=int, default=400)
    parser.add_argument("--fuzz-vertex", type=int, default=200)
    parser.add_argument("--only", metavar="PATTERN")
    parser.add_argument("--work", type=Path, default=REPO / "out" / "shader_oracle")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--show", type=int, default=2)
    parser.add_argument("--tolerance", type=float, default=1e-4)
    parser.add_argument("--localize", type=int, default=60, metavar="STATES")
    args = parser.parse_args()

    if args.collect:
        collect(args.collect.resolve(), args.dumps, args.game)
        return
    if os.name != "nt":
        die("this test runs the HLSL on the WARP driver of Direct3D 11, so it needs Windows")
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    cases = states_under(HERE / "cases", "case/") + states_under(args.dumps, "dump/")
    cases += write_fuzz_states(work / "fuzz", args.seed, args.fuzz_pixel, args.fuzz_vertex)
    if args.only:
        cases = [case for case in cases if fnmatch.fnmatchcase(case.name, args.only)]
    if not cases:
        die("no state to run")
    dumps = [case for case in cases if case.name.startswith("dump/")]
    host = build_host(work, args.jobs)
    run_host(host, work, cases, args.seed)

    games = sorted({case.name.split("/")[1] for case in dumps})
    if dumps:
        where = f"from {', '.join(games)} in {args.dumps}"
    elif args.only:
        where = "the pattern of --only names none"
    else:
        where = f"NONE: {args.dumps} holds no .state file"
    print(f"shader oracle: {len(cases)} states (dumped {len(dumps)} {where})")
    forms = {}
    for case in cases:
        if case.kind == "vertex" and not case.error:
            program = program_of(read_state(case.path)[0])
            forms.setdefault(case.name.split("/")[0], set()).update(i.ops() for i in program)
    every = set().union(*forms.values())
    print(
        f"vertex instruction forms: {len(every)}, {len(forms.get('dump', ()))} of them in the dumps"
    )
    known = load_known()
    new = []
    known_hits = {}
    known_count = 0
    found = []
    totals = {"pixel": [0, 0, 0], "vertex": [0, 0, 0]}
    for case in cases:
        if case.error:
            new.append(case)
            continue
        if case.skipped:
            continue
        mismatches, compared, not_finite = compare(case, args.tolerance)
        totals[case.kind][0] += 1
        totals[case.kind][1] += compared
        totals[case.kind][2] += not_finite
        found += mismatches
    localize(host, work, found, args.tolerance, args.localize)
    for mismatch in found:
        entries = [known_entry(known, key, mismatch) for key in mismatch.keys]
        if all(entries):
            known_count += 1
            for entry in {entry["issue"]: entry for entry in entries}.values():
                known_hits.setdefault(entry["issue"], (entry, []))[1].append(mismatch)
        else:
            new.append(mismatch)
    for kind, (states, compared, not_finite) in totals.items():
        unit = "pixels" if kind == "pixel" else "vertices"
        print(f"{kind}: {states} states, {compared} {unit} compared", end="")
        print(f", {not_finite} not compared (reference not finite)")
    skipped = [case for case in cases if case.skipped]
    if skipped:
        print(f"skipped: {len(skipped)} states ({skipped[0].skipped})")
    for issue, (entry, mismatches) in sorted(known_hits.items()):
        title = f"known #{issue} ({entry['summary']})"
        report_group(title, mismatches, args.show if args.only else 0, entry["keys"])
    if not args.only:
        for entry in known:
            if entry["issue"] not in known_hits:
                summary = f"known #{entry['issue']} ({entry['summary']})"
                print(f"note: {summary} did not occur: remove its entry if it is fixed")
    errors = [item for item in new if isinstance(item, Case)]
    for case in errors[: max(args.show, 1)]:
        print(f"  {case.name}: {case.error[:600]}")
        print(f"    state file: {case.path}")
    new_mismatches = [item for item in new if isinstance(item, Mismatch)]
    if new_mismatches:
        report_group("NEW mismatches", new_mismatches, args.show)
    if new:
        print(
            f"FAIL: {len(new_mismatches)} new mismatches and {len(errors)} states that did not run"
        )
        sys.exit(1)
    compared = f"{totals['pixel'][1]} pixels and {totals['vertex'][1]} vertices"
    print(f"PASS: {compared}, {known_count} of them mismatch and all are known")


if __name__ == "__main__":
    main()
