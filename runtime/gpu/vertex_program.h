#pragma once
#include <cstdint>

namespace gpu {

inline constexpr uint32_t kMacArl = 13;
inline constexpr uint32_t kPositionTemporary = 12;
inline constexpr char kVertexOutputStart[] = "float4(0, 0, 0, 1)";

struct VertexOperand {
    enum Source : uint32_t { Temporary = 1, Input = 2, Constant = 3 };
    uint32_t source;
    uint32_t temporary;
    uint32_t swizzle;
    bool negate;

    uint32_t Lane(uint32_t lane) const { return swizzle >> (6 - 2 * lane) & 3; }
};

struct VertexInstruction {
    uint32_t mac, ilu;
    VertexOperand a, b, c;
    uint32_t input, constant;
    bool relative;
    uint32_t mac_temporary, mac_mask;
    uint32_t ilu_temporary, ilu_mask;
    uint32_t output, output_mask;
    bool output_from_ilu;
    bool last;

    bool Runs() const { return mac || ilu; }
};

inline VertexInstruction DecodeVertexInstruction(const uint32_t* words) {
    auto field = [words](int word, int bit, int length) { return words[word] >> bit & ((1u << length) - 1); };
    VertexInstruction k{};
    k.mac = field(1, 21, 4);
    k.ilu = field(1, 25, 3);
    k.a = {field(2, 26, 2), field(2, 28, 4), field(1, 0, 8), field(1, 8, 1) != 0};
    k.b = {field(2, 11, 2), field(2, 13, 4), field(2, 17, 8), field(2, 25, 1) != 0};
    k.c = {field(3, 28, 2), field(2, 0, 2) << 2 | field(3, 30, 2), field(2, 2, 8), field(2, 10, 1) != 0};
    k.input = field(1, 9, 4);
    k.constant = field(1, 13, 8);
    k.relative = field(3, 1, 1);

    uint32_t temporary = field(3, 20, 4);
    bool mac_writes = k.mac && k.mac != kMacArl;
    bool ilu_takes_r1 = k.mac && k.ilu;
    k.mac_temporary = temporary;
    k.ilu_temporary = k.mac ? 1 : temporary;
    if (mac_writes && temporary <= kPositionTemporary && !(ilu_takes_r1 && temporary == 1)) k.mac_mask = field(3, 24, 4);
    if (k.ilu && k.ilu_temporary <= kPositionTemporary) k.ilu_mask = field(3, 16, 4);

    k.output = field(3, 3, 4);
    k.output_from_ilu = field(3, 2, 1);
    bool to_output_register = field(3, 11, 1);
    if (to_output_register && (k.output_from_ilu ? k.ilu != 0 : mac_writes)) k.output_mask = field(3, 12, 4);
    k.last = field(3, 0, 1);
    return k;
}

}  // namespace gpu
