#include <cstdio>
#include <vector>

#include "gpu/vertex_program.h"

using gpu::CopiedTexcoords;
using gpu::TexcoordSources;

namespace {

constexpr uint32_t kTemporary = 1, kInput = 2, kConstant = 3;
constexpr uint32_t kXyzw = 0x1B, kXyyy = 0x15;
constexpr uint32_t kMov = 1, kDp4 = 7;
constexpr uint32_t kX = 8, kY = 4, kXy = 12, kAll = 15;
constexpr uint32_t kNoOutput = 0, kDiffuse = 3, kT0 = 9, kT1 = 10;

struct Source {
    uint32_t kind, index, swizzle = kXyzw;
    bool negate = false;
};

struct Write {
    uint32_t mac, output, output_mask;
    Source a, b = {kConstant, 0};
    uint32_t temporary = 0, temporary_mask = 0;
    bool ilu = false, last = false;
};

// one instruction of microcode: the MAC, or a MOV of the ILU, which reads operand C
void Put(std::vector<uint32_t>& program, const Write& w) {
    uint32_t input = w.a.kind == kInput ? w.a.index : 0;
    uint32_t constant = w.b.kind == kConstant ? w.b.index : 0;
    uint32_t reg = w.a.kind == kTemporary ? w.a.index : 0;
    uint32_t words[4] = {};
    words[1] = (w.ilu ? 1u << 25 : w.mac << 21) | constant << 13 | input << 9;
    if (w.ilu) {
        words[2] = reg >> 2 | w.a.swizzle << 2 | uint32_t(w.a.negate) << 10;
        words[3] = w.a.kind << 28 | (reg & 3) << 30 | 1u << 2;
    } else {
        words[1] |= uint32_t(w.a.negate) << 8 | w.a.swizzle;
        words[2] = w.a.kind << 26 | reg << 28 | w.b.kind << 11 | kXyzw << 17;
        words[3] = w.temporary << 20 | w.temporary_mask << 24;
    }
    if (w.output_mask) words[3] |= 1u << 11 | w.output_mask << 12 | w.output << 3;
    words[3] |= uint32_t(w.last);
    program.insert(program.end(), words, words + 4);
}

std::vector<uint32_t> Program(std::initializer_list<Write> writes) {
    std::vector<uint32_t> program;
    for (const Write& w : writes) Put(program, w);
    return program;
}

int g_failed = 0, g_ran = 0;

void Check(const char* name, std::initializer_list<Write> writes, TexcoordSources want) {
    TexcoordSources got = CopiedTexcoords(Program(writes));
    g_ran++;
    if (got == want) return;
    g_failed++;
    printf("FAIL %s: got v%d v%d v%d v%d, want v%d v%d v%d v%d\n", name, got[0], got[1], got[2], got[3], want[0],
           want[1], want[2], want[3]);
}

}  // namespace

int main() {
    const Source v9{kInput, 9}, r9{kTemporary, 9, kXyyy};

    Check("a sprite copies its coordinates", {{kMov, kT0, kXy, v9}}, {9, 0, 0, 0});
    Check("a copy of all four lanes", {{kMov, kT0, kAll, v9}}, {9, 0, 0, 0});
    Check("a copy through the ILU", {{.mac = 0, .output = kT1, .output_mask = kXy, .a = v9, .ilu = true}},
          {0, 9, 0, 0});
    Check("a copy in two instructions", {{kMov, kT0, kX, v9}, {kMov, kT0, kY, v9}}, {9, 0, 0, 0});

    // The limousine's tub in The Sims: Bustin' Out: one still layer and one that c141 and c142 scroll
    // (julian-perge/bustinout-recomp#104)
    Check("a scrolled second layer",
          {{kDp4, kNoOutput, 0, v9, {kConstant, 141}, 9, kX},
           {kDp4, kNoOutput, 0, v9, {kConstant, 142}, 9, kY},
           {kMov, kT0, kAll, v9},
           {kMov, kT1, kXy, r9}},
          {9, 0, 0, 0});
    Check("a matrix written straight to the output",
          {{kDp4, kT0, kX, v9, {kConstant, 141}}, {kDp4, kT0, kY, v9, {kConstant, 142}}},
          {0, 0, 0, 0});
    Check("one lane calculated", {{kMov, kT0, kXy, v9}, {kDp4, kT0, kY, v9}}, {0, 0, 0, 0});
    Check("a calculation that a copy replaces", {{kDp4, kT0, kXy, v9}, {kMov, kT0, kXy, v9}}, {9, 0, 0, 0});
    Check("a negated copy", {{kMov, kT0, kXy, {kInput, 9, kXyzw, true}}}, {0, 0, 0, 0});
    Check("a constant", {{kMov, kT0, kXy, {kConstant, 0}}}, {0, 0, 0, 0});
    Check("the position as coordinates", {{kMov, kT0, kXy, {kInput, 0}}}, {0, 0, 0, 0});
    Check("lanes of two registers", {{kMov, kT0, kX, v9}, {kMov, kT0, kY, {kInput, 10}}}, {0, 0, 0, 0});
    Check("another output", {{kMov, kDiffuse, kAll, v9}}, {0, 0, 0, 0});
    Check("an instruction after the last one",
          {{.mac = kMov, .output = kT0, .output_mask = kXy, .a = v9, .last = true}, {kDp4, kT0, kXy, v9}},
          {9, 0, 0, 0});
    Check("no program", {}, {0, 0, 0, 0});

    printf("%s: %d of %d programs\n", g_failed ? "FAIL" : "PASS", g_ran - g_failed, g_ran);
    return g_failed ? 1 : 0;
}
