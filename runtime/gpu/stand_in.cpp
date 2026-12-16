#include "gpu/stand_in.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "gpu/spirv.h"

namespace gpu {

namespace {

enum Register : uint32_t {
    kRegPosition = 12,
    kRegDiffuse = 13,
    kRegSpecular = 14,
    kRegFog = 15,
    kRegPointSize = 16,
    kRegBackDiffuse = 17,
    kRegBackSpecular = 18,
    kRegCoord = 19,
    kRegDiscarded = 23,
    kRegInput = 24,
};

enum InputRegister : uint32_t { kInPosition = 0, kInNormal = 2, kInDiffuse = 3, kInSpecular = 4, kInFog = 5, kInCoord = 9 };

enum BlendValue : uint32_t { kBlendZero = 0, kBlendOne = 1, kBlendAdd = 0x8006 };

enum VertexRead : uint32_t { kReadFloat, kReadFloat2H, kReadUnorm8, kReadBgra8, kReadSnorm16, kReadSint16, kReadPacked };
constexpr uint32_t kReadLanesShift = 4;
constexpr uint32_t kReadWordsShift = 8;
constexpr uint32_t kReadFillRgb = 1 << 12;
constexpr uint32_t kReadFillAlpha = 1 << 13;

constexpr uint32_t kMacMov = 1;
constexpr uint32_t kMacAdd = 3;
constexpr uint32_t kMacMad = 4;
constexpr uint32_t kMacArl = 13;
constexpr uint32_t kMacScreenPosition = 16;
constexpr uint32_t kIluShift = 5;
constexpr uint32_t kClipZ = 1 << 8;
constexpr uint32_t kClipW = 1 << 9;
constexpr uint32_t kOutFromIlu = 1 << 10;
constexpr uint32_t kReadsX = 1 << 11;
constexpr uint32_t kReadsY = 1 << 12;
constexpr uint32_t kReadsZ = 1 << 13;
constexpr uint32_t kFetches = 1 << 14;
constexpr uint32_t kFetchShift = 15;

constexpr uint32_t kOperandSwizzleShift = 8;
constexpr uint32_t kOperandConstant = 1 << 16;
constexpr uint32_t kOperandRelative = 1 << 17;
constexpr uint32_t kOperandNegate = 1u << 31;
constexpr uint32_t kWriteShift = 20;
constexpr uint32_t kWriteMaskShift = 26;
constexpr uint32_t kSwizzleXyzw = 0x1B;

enum CoordSource : uint32_t {
    kCoordSet,
    kCoordNormal,
    kCoordPosition,
    kCoordReflection,
    kCoordSet1,
    kCoordSet2,
    kCoordSet3,
};
constexpr uint32_t kCoordSourceShift = 8;
constexpr uint32_t kCoordLastShift = 12;
constexpr uint32_t kCoordTransform = 1 << 16;
constexpr uint32_t kCoordProjected = 1 << 17;
constexpr uint32_t kCoordThird = 1 << 18;

enum Pick : uint32_t {
    kPickR0,
    kPickR1,
    kPickV0,
    kPickV1,
    kPickT0,
    kPickT1,
    kPickT2,
    kPickT3,
    kPickFog,
    kPickSum,
    kPickProduct,
    kPickNothing,
};
constexpr uint32_t kRegisters = 8;
constexpr uint32_t kPickRegister = 15;
constexpr uint32_t kPickAlpha = 1 << 4;
constexpr uint32_t kPickClamps = 1 << 5;

constexpr uint32_t kPixelQuad = 1 << 0;
constexpr uint32_t kPixelTwoSided = 1 << 1;
constexpr uint32_t kPixelAlphaTest = 1 << 2;
constexpr uint32_t kPixelAddsV1 = 1 << 3;
constexpr uint32_t kPixelV1ByR0 = 1 << 4;
constexpr uint32_t kPixelV1ByT0 = 1 << 5;
constexpr uint32_t kPixelFogs = 1 << 6;
constexpr uint32_t kPixelTextureAlpha = 1 << 7;
constexpr uint32_t kPixelFinal = 1 << 8;
constexpr uint32_t kPixelSumClamps = 1 << 9;
constexpr uint32_t kPixelSumInvertsV1 = 1 << 10;
constexpr uint32_t kPixelSumInvertsR0 = 1 << 11;

constexpr uint32_t kPlainTextures = 2;
constexpr uint32_t kPlainSums = 8;

constexpr uint32_t kStageR0Rgb = 1 << 0;
constexpr uint32_t kStageR0Alpha = 1 << 1;
constexpr uint32_t kStageR1Rgb = 1 << 2;
constexpr uint32_t kStageR1Alpha = 1 << 3;
constexpr uint32_t kStageAddsCd = 1 << 4;
constexpr uint32_t kStageAbDot = 1 << 5;
constexpr uint32_t kStageCdDot = 1 << 6;
constexpr uint32_t kStageMuxRgb = 1 << 7;
constexpr uint32_t kStageMuxAlpha = 1 << 8;
constexpr uint32_t kStageMuxMsb = 1 << 9;
constexpr uint32_t kStageAny = 1 << 10;
constexpr uint32_t kStageSlotsShift = 16;
constexpr uint32_t kSlotBits = 3;
constexpr uint32_t kSlotAlpha = 4;

constexpr uint32_t kWriteBits = 5;
constexpr uint32_t kWriteUsed = 1 << 3;
constexpr uint32_t kWriteBlue = 1 << 4;

constexpr uint32_t kModeClipPlane = 5;
constexpr uint32_t kTexelSampled = 1 << 5;
constexpr uint32_t kTexelCoords = 1 << 6;
constexpr uint32_t kTexelDivided = 1 << 7;
constexpr uint32_t kTexelRect = 1 << 8;
constexpr uint32_t kTexelTarget = 1 << 9;
constexpr uint32_t kTexelWide = 1 << 10;
constexpr uint32_t kTexelCube = 1 << 11;
constexpr uint32_t kTexelKill = 1 << 12;
constexpr uint32_t kTexelClips = 1 << 13;
constexpr uint32_t kTexelShadowShift = 14;
constexpr uint32_t kTexelSourceShift = 16;
constexpr uint32_t kTexelDotShift = 18;
constexpr uint32_t kTexelNextSourceShift = 20;
constexpr uint32_t kTexelNextDotShift = 22;
constexpr uint32_t kTexelPlanesShift = 24;
constexpr uint32_t kTexelDependent = 1 << 28;
constexpr uint32_t kTexelDots = 1 << 29;
constexpr uint32_t kTexelMode = 31;

constexpr uint32_t kArgComplement = 0x10;
constexpr uint32_t kArgAlpha = 0x20;

struct Number {
    const char* name;
    uint32_t value;
};

std::string Defines(const Number* numbers, size_t count) {
    std::string s;
    for (size_t i = 0; i < count; i++) {
        char line[64];
        snprintf(line, sizeof(line), "#define %s 0x%X\n", numbers[i].name, numbers[i].value);
        s += line;
    }
    return s;
}

const char* kConstantsHlsl = R"(
struct Operand {
    float4 offset;
    float4 map;
};
struct Stage {
    uint4 k;
    float4 offset;
    Operand a, b, c, d;
};
cbuffer StandIn : register(b2) {
    uint4 draw;
    uint4 material;
    uint4 coords;
    uint4 inputs[16];
    uint4 pixel;
    uint4 textures;
    Stage stages[STAGES];
    uint4 microcode[136];
};
)";

constexpr Number kVertexNumbers[] = {
    {"STAGES", kStandInSums + 2},
    {"REG_POSITION", kRegPosition}, {"REG_DIFFUSE", kRegDiffuse}, {"REG_SPECULAR", kRegSpecular}, {"REG_FOG", kRegFog},
    {"REG_BACK_DIFFUSE", kRegBackDiffuse}, {"REG_BACK_SPECULAR", kRegBackSpecular}, {"REG_COORD", kRegCoord},
    {"REG_INPUT", kRegInput},
    {"IN_POSITION", kInPosition}, {"IN_NORMAL", kInNormal}, {"IN_DIFFUSE", kInDiffuse}, {"IN_SPECULAR", kInSpecular},
    {"IN_COORD", kInCoord},
    {"READ_FLOAT", kReadFloat}, {"READ_FLOAT2H", kReadFloat2H}, {"READ_UNORM8", kReadUnorm8}, {"READ_BGRA8", kReadBgra8},
    {"READ_SNORM16", kReadSnorm16}, {"READ_SINT16", kReadSint16},
    {"READ_LANES", kReadLanesShift}, {"READ_WORDS", kReadWordsShift}, {"READ_FILL_RGB", kReadFillRgb},
    {"READ_FILL_ALPHA", kReadFillAlpha},
    {"MAC_ARL", kMacArl}, {"MAC_SCREEN_POSITION", kMacScreenPosition}, {"ILU_SHIFT", kIluShift},
    {"CLIP_Z", kClipZ}, {"CLIP_W", kClipW}, {"OUT_FROM_ILU", kOutFromIlu}, {"READS_X", kReadsX}, {"READS_Y", kReadsY},
    {"READS_Z", kReadsZ}, {"FETCHES", kFetches}, {"FETCH", kFetchShift},
    {"OPERAND_CONSTANT", kOperandConstant}, {"OPERAND_RELATIVE", kOperandRelative}, {"OPERAND_NEGATE", kOperandNegate},
    {"WRITE_SHIFT", kWriteShift}, {"WRITE_MASK_SHIFT", kWriteMaskShift},
    {"COORD_SOURCE", kCoordSourceShift}, {"COORD_LAST", kCoordLastShift}, {"COORD_TRANSFORM", kCoordTransform},
    {"COORD_PROJECTED", kCoordProjected}, {"COORD_THIRD", kCoordThird},
};

const char* kVertexReadHlsl = R"(
uint ReadWord(uint at) {
    uint shift = (at & 3) * 8;
    uint word = vertices.Load(at & ~3u);
    if (shift != 0) word = word >> shift | vertices.Load((at & ~3u) + 4) << (32 - shift);
    return word;
}

float4 NearestOver255(uint4 n) {
    return asfloat(asuint(float4(n * 0x10101) / 16777216) + min(n, 1));
}

float4 ReadInput(uint4 element, uint id) {
    uint at = element.x + id * element.y;
    uint words = element.z >> READ_WORDS & 15;
    uint4 w = 0;
    if (words > 0) w.x = ReadWord(at);
    if (words > 1) w.y = ReadWord(at + 4);
    if (words > 2) w.z = ReadWord(at + 8);
    if (words > 3) w.w = ReadWord(at + 12);
    uint4 bytes = uint4(w.x, w.x >> 8, w.x >> 16, w.x >> 24) & 255;
    int4 shorts = int4(int(w.x << 16), int(w.x), int(w.y << 16), int(w.y)) >> 16;
    float4 v;
    switch (element.z & 15) {
        case READ_FLOAT: v = asfloat(w); break;
        case READ_FLOAT2H: v = float4(asfloat(w.xy), 0, asfloat(w.z)); break;
        case READ_UNORM8: v = NearestOver255(bytes); break;
        case READ_BGRA8: v = NearestOver255(bytes.zyxw); break;
        case READ_SNORM16: v = max(float4(shorts) / 32767, -1); break;
        case READ_SINT16: v = float4(shorts); break;
        default: v = UnpackNp3(w.x); break;
    }
    float rgb = element.z & READ_FILL_RGB ? 1 : 0;
    float4 fill = float4(rgb, rgb, rgb, element.z & READ_FILL_ALPHA ? 1 : 0);
    uint lanes = element.z >> READ_LANES & 15;
    return uint4(0, 1, 2, 3) < uint4(lanes, lanes, lanes, lanes) ? v : fill;
}
)";

const char* kVertexProgramHlsl = R"(
static precise float4 R0 = 0, R1 = 0, R2 = 0, R3 = 0, R4 = 0, R5 = 0, R6 = 0, R7 = 0, R8 = 0, R9 = 0, R10 = 0, R11 = 0;
static precise float4 oPos = 0;
static float4 oD0 = 0, oD1 = 0, oB0 = 0, oB1 = 0, oT0 = 0, oT1 = 0, oT2 = 0, oT3 = 0;
static float oFog = 0;
static float4 fetched = 0;
static int a0 = 0;

float Lane(float4 v, uint k) {
    float2 h = k & 2 ? v.zw : v.xy;
    return k & 1 ? h.y : h.x;
}

float4 Temporary(uint at) {
    bool a = at & 1, b = at & 2, high = at & 4;
    precise float4 x0 = a ? R1 : R0, x2 = a ? R3 : R2, x4 = a ? R5 : R4;
    precise float4 x6 = a ? R7 : R6, x8 = a ? R9 : R8, x10 = a ? R11 : R10;
    precise float4 y0 = b ? x2 : x0, y4 = b ? x6 : x4, y8 = b ? x10 : x8;
    precise float4 below = high ? y4 : y0, above = high ? oPos : y8, v = at & 8 ? above : below;
    return v;
}

float4 Operand4(uint k) {
    int at = int(k & 255);
    if (k & OPERAND_RELATIVE) at += a0;
    float4 v;
    if (k & OPERAND_CONSTANT) v = c[clamp(at, 0, 191)];
    else if ((k & 255) >= REG_INPUT) v = fetched;
    else v = Temporary(k & 255);
    v = float4(Lane(v, k >> 14), Lane(v, k >> 12), Lane(v, k >> 10), Lane(v, k >> 8));
    return asfloat(asuint(v) ^ (k & OPERAND_NEGATE));
}

float4 Mac(uint op, float4 x, float4 y, float4 z) {
    precise float4 v = 0;
    switch (op) {
        case 1: case MAC_ARL: v = x; break;
        case 2: v = mac_mul(x, y); break;
        case 3: v = x + z; break;
        case 4: v = mac_mul(x, y) + z; break;
        case 5: v = dot(x.xyz, y.xyz).xxxx; break;
        case 6: v = dot(float4(x.xyz, 1), y).xxxx; break;
        case 7: v = dot(x, y).xxxx; break;
        case 8: v = float4(1, x.y * y.y, x.z, y.w); break;
        case 9: v = min(x, y); break;
        case 10: v = max(x, y); break;
        case 11: v = (float4)(x < y); break;
        case 12: v = (float4)(x >= y); break;
        case MAC_SCREEN_POSITION: v = float4(x.xy, x.z / surf.z, x.w == 0 ? 1 : 1 / x.w); break;
    }
    return v;
}

float4 Ilu(uint op, float4 z) {
    precise float4 v = 0;
    switch (op) {
        case 1: v = z; break;
        case 2: v = ilu_rcp(z.x); break;
        case 3: v = ilu_rcc(z.x); break;
        case 4: v = ilu_rsq(z.x); break;
        case 5: v = ilu_exp(z.x); break;
        case 6: v = ilu_log(z.x); break;
        case 7: v = ilu_lit(z); break;
    }
    return v;
}

float4 Masked(uint k, float4 v, float4 old) {
    uint mask = k >> WRITE_MASK_SHIFT;
    return (uint4(8, 4, 2, 1) & uint4(mask, mask, mask, mask)) != 0 ? v : old;
}

void WriteTemporary(uint k, float4 v) {
    switch (k >> WRITE_SHIFT & 63) {
        case 0: R0 = Masked(k, v, R0); break;
        case 1: R1 = Masked(k, v, R1); break;
        case 2: R2 = Masked(k, v, R2); break;
        case 3: R3 = Masked(k, v, R3); break;
        case 4: R4 = Masked(k, v, R4); break;
        case 5: R5 = Masked(k, v, R5); break;
        case 6: R6 = Masked(k, v, R6); break;
        case 7: R7 = Masked(k, v, R7); break;
        case 8: R8 = Masked(k, v, R8); break;
        case 9: R9 = Masked(k, v, R9); break;
        case 10: R10 = Masked(k, v, R10); break;
        case 11: R11 = Masked(k, v, R11); break;
        case REG_POSITION: oPos = Masked(k, v, oPos); break;
    }
}

void WriteOutput(uint k, float4 v) {
    switch (k >> WRITE_SHIFT & 63) {
        case REG_POSITION: oPos = Masked(k, v, oPos); break;
        case REG_DIFFUSE: oD0 = Masked(k, v, oD0); break;
        case REG_SPECULAR: oD1 = Masked(k, v, oD1); break;
        case REG_FOG: oFog = Masked(k, v, oFog.xxxx).x; break;
        case REG_BACK_DIFFUSE: oB0 = Masked(k, v, oB0); break;
        case REG_BACK_SPECULAR: oB1 = Masked(k, v, oB1); break;
        case REG_COORD: oT0 = Masked(k, v, oT0); break;
        case REG_COORD + 1: oT1 = Masked(k, v, oT1); break;
        case REG_COORD + 2: oT2 = Masked(k, v, oT2); break;
        case REG_COORD + 3: oT3 = Masked(k, v, oT3); break;
    }
}
)";

const char* kFixedTransformHlsl = R"(
static float4 in_position = 0, in_normal = 0, in_diffuse = 0, in_specular = 0;
static float4 in_coord0 = 0, in_coord1 = 0, in_coord2 = 0, in_coord3 = 0;

void ReadFixedInputs(uint id) {
    for (uint left = draw.y; left != 0; left &= left - 1) {
        uint at = firstbitlow(left);
        float4 v = ReadInput(inputs[at], id);
        switch (at) {
            case IN_POSITION: in_position = v; break;
            case IN_NORMAL: in_normal = v; break;
            case IN_DIFFUSE: in_diffuse = v; break;
            case IN_SPECULAR: in_specular = v; break;
            case IN_COORD: in_coord0 = v; break;
            case IN_COORD + 1: in_coord1 = v; break;
            case IN_COORD + 2: in_coord2 = v; break;
            case IN_COORD + 3: in_coord3 = v; break;
        }
    }
}

float4 Material(uint source, float4 value) { return source == 0 ? value : source == 1 ? in_diffuse : in_specular; }

float4 Coordinates(uint k, uint t, float3 vn, float3 vp) {
    float4 first = k & 1 ? in_coord1 : in_coord0, second = k & 1 ? in_coord3 : in_coord2, v = k & 2 ? second : first;
    switch (k >> COORD_SOURCE & 7) {
        case 1: v = float4(vn, 1); break;
        case 2: v = float4(vp, 1); break;
        case 3: v = float4(reflect(normalize(vp), vn), 1); break;
        case 4: v = float4(v.x, 1, 0, 0); break;
        case 5: v = float4(v.xy, 1, 0); break;
        case 6: v = float4(v.xyz, 1); break;
    }
    if (k & COORD_TRANSFORM) {
        float4 tc = mul(v, tm[t]);
        if (k & COORD_PROJECTED) v = float4(tc.xyz, Lane(tc, k >> COORD_LAST));
        else v = float4(tc.xy, k & COORD_THIRD ? tc.z : 0, 1);
    }
    return v;
}

float ReversedClip(float wz, float w);

VOut FixedTransform(uint id) {
    ReadFixedInputs(id);
    uint light = draw.z, types = draw.w;
    float4 ip = float4(in_position.xyz, 1);
    precise float4 cp = mul(ip, wvp);
    float3 vp = mul(ip, wv).xyz;
    float3 vn = mul(float4(in_normal.xyz, 0), wvn).xyz;
    if (light & 8) vn = dot(vn, vn) > 0 ? normalize(vn) : vn;
    oD0 = in_diffuse;
    oD1 = in_specular;
    if (light & 1) {
        float4 md = Material(material.x, mat[0]), ms = Material(material.y, mat[2]);
        float4 ma = Material(material.z, mat[1]), me = Material(material.w, mat[3]);
        float3 la = 0, ld = 0, ls = 0;
        float3 eye = float3(0, 0, 1);
        if (light & 4) eye = -normalize(vp);
        for (uint n = 0; n < 8; n++) {
            uint type = types >> (n * 2) & 3, b = n * 7;
            if (type != 0) {
                float3 l;
                float att = 1;
                if (type == 3) {
                    l = -normalize(lt[b + 4].xyz);
                } else {
                    float3 d = lt[b + 3].xyz - vp, k = lt[b + 5].xyz;
                    float dist = length(d);
                    l = d / max(dist, 1e-6);
                    att = dist > lt[b + 3].w ? 0 : 1 / max(k.x + k.y * dist + k.z * dist * dist, 1e-6);
                    if (type == 2) {
                        float rho = dot(-l, normalize(lt[b + 4].xyz)), inner = lt[b + 6].x, outer = lt[b + 6].y;
                        float edge = pow(saturate((rho - outer) / (inner - outer)), lt[b + 4].w);
                        att *= rho > inner ? 1 : rho <= outer ? 0 : edge;
                    }
                }
                la += att * lt[b + 2].rgb;
                float nl = dot(vn, l);
                ld += att * lt[b].rgb * max(nl, 0);
                if ((light & 2) && nl > 0) ls += att * lt[b + 1].rgb * pow(max(dot(vn, normalize(l + eye)), 0), mat[4].x);
            }
        }
        oD0 = float4(me.rgb + ma.rgb * (amb.rgb + la) + md.rgb * ld, md.a);
        oD1 = 0;
        if (light & 2) oD1 = float4(ms.rgb * ls, ms.a);
    }
    oT0 = Coordinates(coords.x, 0, vn, vp);
    oT1 = Coordinates(coords.y, 1, vn, vp);
    oT2 = Coordinates(coords.z, 2, vn, vp);
    oT3 = Coordinates(coords.w, 3, vn, vp);
)";

const char* kVertexMainHlsl = R"(
VOut main(uint id : SV_VertexID) {
    if (draw.x != 0) return FixedTransform(id);
    oD0 = oD1 = oB0 = oB1 = oT0 = oT1 = oT2 = oT3 = float4(0, 0, 0, 1);
    precise float4 clip_zv = 0, clip_zr = 0, clip_wv = 1, clip_wr = 0;
    for (uint n = 0; n < draw.y; n++) {
        uint4 k = microcode[n];
        uint mac = k.x & 31, ilu = k.x >> ILU_SHIFT & 7;
        if (k.x & FETCHES) fetched = ReadInput(inputs[k.x >> FETCH & 15], id);
        precise float4 x = 0, y = 0, z = 0, mr = 0, ir = 0;
        if (k.x & READS_X) x = Operand4(k.y);
        if (k.x & READS_Y) y = Operand4(k.z);
        if (k.x & READS_Z) z = Operand4(k.w);
        if (mac != 0) mr = Mac(mac, x, y, z);
        if (ilu != 0) ir = Ilu(ilu, z);
        if (k.x & (CLIP_Z | CLIP_W)) {
            float4 v = mac == 6 ? float4(x.xyz, 1) : x;
            if (k.x & CLIP_Z) {
                clip_zv = v;
                clip_zr = y;
            } else {
                clip_wv = v;
                clip_wr = y;
            }
        }
        if (mac == MAC_ARL) a0 = mac_arl(mr.x);
        if (k.y >> WRITE_MASK_SHIFT & 15) WriteTemporary(k.y, mr);
        if (k.z >> WRITE_MASK_SHIFT & 15) WriteTemporary(k.z, ir);
        if (k.w >> WRITE_MASK_SHIFT & 15) WriteOutput(k.w, k.x & OUT_FROM_ILU ? ir : mr);
    }
)";

constexpr Number kPixelNumbers[] = {
    {"STAGES", kStandInSums + 2},
    {"PICK_R0", kPickR0}, {"PICK_R1", kPickR1}, {"PICK_V0", kPickV0}, {"PICK_V1", kPickV1}, {"PICK_T0", kPickT0},
    {"PICK_T1", kPickT1}, {"PICK_T2", kPickT2}, {"PICK_T3", kPickT3}, {"PICK_FOG", kPickFog}, {"PICK_SUM", kPickSum},
    {"PICK_PRODUCT", kPickProduct}, {"PICK_REGISTER", kPickRegister}, {"PICK_ALPHA", kPickAlpha},
    {"PICK_CLAMPS", kPickClamps},
    {"PIXEL_QUAD", kPixelQuad}, {"PIXEL_TWO_SIDED", kPixelTwoSided}, {"PIXEL_ALPHA_TEST", kPixelAlphaTest},
    {"PIXEL_ADDS_V1", kPixelAddsV1}, {"PIXEL_V1_BY_R0", kPixelV1ByR0}, {"PIXEL_V1_BY_T0", kPixelV1ByT0},
    {"PIXEL_FOGS", kPixelFogs},
    {"PIXEL_TEXTURE_ALPHA", kPixelTextureAlpha}, {"PIXEL_FINAL", kPixelFinal}, {"PIXEL_SUM_CLAMPS", kPixelSumClamps},
    {"PIXEL_SUM_INVERTS_V1", kPixelSumInvertsV1}, {"PIXEL_SUM_INVERTS_R0", kPixelSumInvertsR0},
    {"STAGE_R0_RGB", kStageR0Rgb}, {"STAGE_R0_ALPHA", kStageR0Alpha}, {"STAGE_R1_RGB", kStageR1Rgb},
    {"STAGE_R1_ALPHA", kStageR1Alpha}, {"STAGE_ADDS_CD", kStageAddsCd}, {"STAGE_AB_DOT", kStageAbDot},
    {"STAGE_CD_DOT", kStageCdDot}, {"STAGE_MUX_RGB", kStageMuxRgb}, {"STAGE_MUX_ALPHA", kStageMuxAlpha},
    {"STAGE_MUX_MSB", kStageMuxMsb}, {"STAGE_ANY", kStageAny}, {"STAGE_SLOTS", kStageSlotsShift},
    {"SLOT_BITS", kSlotBits}, {"SLOT_ALPHA", kSlotAlpha},
    {"FINAL_STAGE", kStandInSums}, {"WRITE_BITS", kWriteBits}, {"WRITE_USED", kWriteUsed}, {"WRITE_BLUE", kWriteBlue},
    {"TEXEL_MODE", kTexelMode}, {"TEXEL_SAMPLED", kTexelSampled}, {"TEXEL_COORDS", kTexelCoords},
    {"TEXEL_DIVIDED", kTexelDivided},
    {"TEXEL_RECT", kTexelRect}, {"TEXEL_TARGET", kTexelTarget}, {"TEXEL_WIDE", kTexelWide}, {"TEXEL_CUBE", kTexelCube},
    {"TEXEL_KILL", kTexelKill}, {"TEXEL_CLIPS", kTexelClips}, {"TEXEL_SHADOW", kTexelShadowShift},
    {"TEXEL_SOURCE", kTexelSourceShift}, {"TEXEL_DOT", kTexelDotShift}, {"TEXEL_NEXT_SOURCE", kTexelNextSourceShift},
    {"TEXEL_NEXT_DOT", kTexelNextDotShift}, {"TEXEL_PLANES", kTexelPlanesShift}, {"TEXEL_DEPENDENT", kTexelDependent},
    {"TEXEL_DOTS", kTexelDots},
};

const char* kTexelHlsl = R"(
static float4 r0 = 0, r1 = 0, v0 = 0, v1 = 0, t0 = 0, t1 = 0, t2 = 0, t3 = 0;
static float4 coord0 = 0, coord1 = 0, coord2 = 0, coord3 = 0;
static float dot1 = 0, dot2 = 0, dot3 = 0;
static float fog = 0;

float3 DotInput(uint map, float3 u) {
    if (map == 1) u = sbyte(u, 128, 128, 127);
    else if (map == 2) u = sbyte(u, -0.5, 255.5, 127.5);
    else if (map == 3) u = sbyte(u, 0, 256, 127);
    return u;
}

float4 Source(uint k) {
    k &= 3;
    return k == 0 ? t0 : k == 1 ? t1 : t2;
}

float2 TexUv(uint k, float2 uv, float4 size, float shift, float side) {
    if (k & (TEXEL_RECT | TEXEL_TARGET)) {
        uv = uv / (k & TEXEL_RECT ? size.xy : 1) + size.zw;
        if (k & TEXEL_TARGET) {
            uv = uv * float2(1 - side, 1) + float2(side * 0.5, 0);
            uv = uv + shift * (ddx(uv) + ddy(uv));
        }
        return uv;
    }
    return uv + size.zw;
}

float2 Bumped(float2 uv, float3 bgr, float4 by) {
    float2 duv = sbyte(bgr, 0, 256, 127).xy;
    return uv + float2(dot(by.xz, duv), dot(by.yw, duv));
}

bool Clipped(uint k, float4 q) {
    uint planes = k >> TEXEL_PLANES;
    bool4 kept_below = (uint4(1, 2, 4, 8) & uint4(planes, planes, planes, planes)) != 0;
    return any((q < 0) != kept_below);
}
)";

const char* kSumHlsl = R"(
float4 Factor(uint k, float4 a, float4 b, float4 c, float4 d, Operand o) {
    float4 x = k & 1 ? b : a, y = k & 1 ? d : c;
    x = k & 2 ? y : x;
    return (k & SLOT_ALPHA ? x.aaaa : x) * o.map.xxxy + o.offset;
}

void Combine(uint n) {
    uint k = stages[n].k.x, slots = k >> STAGE_SLOTS;
    float4 v = Factor(slots, t0, t1, r1, r0, stages[n].a) * Factor(slots >> SLOT_BITS, r0, v0, t0, t1, stages[n].b) +
               stages[n].offset.xxxy;
    if (k & STAGE_ADDS_CD) {
        v += Factor(slots >> (2 * SLOT_BITS), t0, t1, r1, r0, stages[n].c) *
             Factor(slots >> (3 * SLOT_BITS), r0, v0, t0, t1, stages[n].d);
    }
    v = clamp(v, stages[n].offset.z, 1);
    r0 = float4(k & STAGE_R0_RGB ? v.rgb : r0.rgb, k & STAGE_R0_ALPHA ? v.a : r0.a);
    r1 = float4(k & STAGE_R1_RGB ? v.rgb : r1.rgb, k & STAGE_R1_ALPHA ? v.a : r1.a);
}

float ByAlpha() { return pixel.x & PIXEL_V1_BY_R0 ? r0.a : pixel.x & PIXEL_V1_BY_T0 ? t0.a : 1; }
)";

const char* kAnyHlsl = R"(
float4 AnyRegister(uint k, float3 sum, float3 product) {
    float4 v = 0;
    switch (k & PICK_REGISTER) {
        case PICK_R0: v = r0; break;
        case PICK_R1: v = r1; break;
        case PICK_V0: v = v0; break;
        case PICK_V1: v = v1; break;
        case PICK_T0: v = t0; break;
        case PICK_T1: v = t1; break;
        case PICK_T2: v = t2; break;
        case PICK_T3: v = t3; break;
        case PICK_FOG: v = float4(fogcolor.rgb, fog); break;
        case PICK_SUM: v = float4(sum, 0); break;
        case PICK_PRODUCT: v = float4(product, 0); break;
    }
    return k & PICK_CLAMPS ? min(v, 1) : v;
}

float4 AnyFactor(uint rgb, uint alpha, float3 sum, Operand o) {
    float4 x = AnyRegister(rgb, sum, 0), y = AnyRegister(alpha, sum, 0);
    float4 v = float4(rgb & PICK_ALPHA ? x.aaa : x.rgb, alpha & PICK_ALPHA ? y.a : y.b);
    return max(v, o.map.zzzw) * o.map.xxxy + o.offset;
}

void Write(uint at, bool rgb, bool alpha, float4 v) {
    switch (at & 7) {
        case PICK_R0: r0 = float4(rgb ? v.rgb : r0.rgb, alpha ? v.a : r0.a); break;
        case PICK_R1: r1 = float4(rgb ? v.rgb : r1.rgb, alpha ? v.a : r1.a); break;
        case PICK_V0: v0 = float4(rgb ? v.rgb : v0.rgb, alpha ? v.a : v0.a); break;
        case PICK_V1: v1 = float4(rgb ? v.rgb : v1.rgb, alpha ? v.a : v1.a); break;
        case PICK_T0: t0 = float4(rgb ? v.rgb : t0.rgb, alpha ? v.a : t0.a); break;
        case PICK_T1: t1 = float4(rgb ? v.rgb : t1.rgb, alpha ? v.a : t1.a); break;
        case PICK_T2: t2 = float4(rgb ? v.rgb : t2.rgb, alpha ? v.a : t2.a); break;
        case PICK_T3: t3 = float4(rgb ? v.rgb : t3.rgb, alpha ? v.a : t3.a); break;
    }
}

void CombineAny(uint n) {
    uint4 w = stages[n].k;
    float3 both = v1.rgb + r0.rgb;
    float4 a = AnyFactor(w.y, w.z, both, stages[n].a), b = AnyFactor(w.y >> 8, w.z >> 8, both, stages[n].b);
    float4 c = AnyFactor(w.y >> 16, w.z >> 16, both, stages[n].c), d = AnyFactor(w.y >> 24, w.z >> 24, both, stages[n].d);
    float4 ab = a * b, cd = c * d, offset = stages[n].offset.xxxy;
    if (w.x & STAGE_AB_DOT) ab.rgb = dot(a.rgb, b.rgb);
    if (w.x & STAGE_CD_DOT) cd.rgb = dot(c.rgb, d.rgb);
    bool second = w.x & STAGE_MUX_MSB ? r0.a >= 0.5 : (uint(r0.a * 255) & 1) == 1;
    float4 sum = ab + cd, picked = second ? cd : ab;
    sum = float4(w.x & STAGE_MUX_RGB ? picked.rgb : sum.rgb, w.x & STAGE_MUX_ALPHA ? picked.a : sum.a);
    for (uint i = 0; i < 6; i++) {
        uint to = w.w >> (i * WRITE_BITS);
        float4 v = clamp((i % 3 == 0 ? ab : i % 3 == 1 ? cd : sum) + offset, stages[n].offset.z, 1);
        if (to & WRITE_BLUE) v.a = v.b;
        if (to & WRITE_USED) Write(to, i < 3, i >= 3 || (to & WRITE_BLUE), v);
    }
}

float3 FinalFactor(uint k, float3 sum, float3 product, Operand o) {
    float4 v = AnyRegister(k, sum, product);
    return max(k & PICK_ALPHA ? v.aaa : v.rgb, o.map.z) * o.map.x + o.offset.rgb;
}

float4 FinalCombine() {
    uint4 w = stages[FINAL_STAGE].k;
    float3 x = pixel.x & PIXEL_SUM_INVERTS_V1 ? 1 - v1.rgb : v1.rgb;
    float3 y = pixel.x & PIXEL_SUM_INVERTS_R0 ? 1 - r0.rgb : r0.rgb;
    float3 sum = pixel.x & PIXEL_SUM_CLAMPS ? saturate(x + y) : x + y;
    float3 e = FinalFactor(w.z, sum, 0, stages[FINAL_STAGE + 1].a);
    float3 f = FinalFactor(w.z >> 8, sum, 0, stages[FINAL_STAGE + 1].b);
    float3 product = e * f;
    float3 a = FinalFactor(w.y, sum, product, stages[FINAL_STAGE].a);
    float3 b = FinalFactor(w.y >> 8, sum, product, stages[FINAL_STAGE].b);
    float3 c = FinalFactor(w.y >> 16, sum, product, stages[FINAL_STAGE].c);
    float3 d = FinalFactor(w.y >> 24, sum, product, stages[FINAL_STAGE].d);
    return float4(d + lerp(c, b, a), FinalFactor(w.z >> 16, sum, product, stages[FINAL_STAGE + 1].c).b);
}
)";

const char* kPixelHeadHlsl = R"(
float4 main(VOut i, bool front : SV_IsFrontFace) : SV_Target {
    VOut o = i;
    v0 = o.d0;
    bool kill = false;
    uint k;
)";

const char* kAnyStartHlsl = R"(
    t0 = t1 = t2 = t3 = float4(0, 0, 0, 1);
)";

const char* kPlainHeadHlsl = R"(
    if (DISCARDS && kill) discard;
)";

const char* kPlainTailHlsl = R"(
    float4 outc = r0;
    if (pixel.x & PIXEL_ADDS_V1) outc.rgb += o.d1.rgb * ByAlpha();
)";

const char* kAnyTailHlsl = R"(
    if (DISCARDS && kill) discard;
    bool back = (pixel.x & PIXEL_TWO_SIDED) && !front;
    v0 = back ? o.b0 : o.d0;
    v1 = back ? o.b1 : o.d1;
    if (misc.w == 0) v1 = float4(0, 0, 0, 1);
    fog = saturate(o.fogamt);
    r0.a = pixel.x & PIXEL_TEXTURE_ALPHA ? t0.a : 1;
    for (uint n = 0; n < pixel.y; n++) {
        if (stages[n].k.x & STAGE_ANY) CombineAny(n);
        else Combine(n);
    }
    float4 outc = r0;
    if (pixel.x & PIXEL_FINAL) outc = FinalCombine();
    if (pixel.x & PIXEL_ADDS_V1) outc.rgb += v1.rgb * ByAlpha();
)";

const char* kPixelEndHlsl = R"(
    if (pixel.x & PIXEL_FOGS) outc = float4(lerp(fogcolor.rgb, saturate(outc.rgb), saturate(o.fogamt)), saturate(outc.a));
    if (DISCARDS && (pixel.x & PIXEL_ALPHA_TEST)) alphatest(outc.a);
    outc.rgb = saturate(outc.rgb);
    return outc;
}
)";

const char* kStageCoordHlsl = R"(
    coord$i = o.tc$i;
    if (pixel.x & PIXEL_QUAD) coord$i = unstretch(o.tc$i, o.e);
)";

const char* kStageDotsHlsl = R"(
    if (k & TEXEL_DOTS) dot$i = dot(coord$i.xyz, DotInput(k >> TEXEL_DOT & 3, Source(k >> TEXEL_SOURCE).rgb));
)";

const char* kStageSampleHlsl = R"(
    float3 at = coord$i.xyz / (k & TEXEL_DIVIDED ? coord$i.w : 1);
)";

const char* kStageDependentHlsl = R"(
        if (k & TEXEL_DEPENDENT) {
            float4 source = Source(k >> TEXEL_SOURCE);
            uint mode = k & TEXEL_MODE;
            float z = k & TEXEL_CUBE ? 1 : 0;
            if (mode == 0xF) at = float3(source.ar, z);
            else if (mode == 0x10) at = float3(source.gb, z);
            else if (mode <= 7) at = float3(Bumped(coord$i.xy, source.bgr, bumpmat[$i]), z);
)";

const char* kStage2DependentHlsl = R"(
            else if (mode == 9) at = float3(dot1, dot2, z);
            else {
                float4 next = o.tc3;
                if (pixel.x & PIXEL_QUAD) next = unstretch(o.tc3, o.e);
                float3 by = DotInput(k >> TEXEL_NEXT_DOT & 3, Source(k >> TEXEL_NEXT_SOURCE).rgb);
                at = float3(dot1, dot2, dot(next.xyz, by));
            }
)";

const char* kStage3DependentHlsl = R"(
            else if (mode == 9) at = float3(dot2, dot3, z);
            else {
                at = float3(dot1, dot2, dot3);
                float3 eye = float3(coord1.w, coord2.w, coord3.w);
                if (mode == 0xC) at = 2 * at * dot(at, eye) / dot(at, at) - eye;
            }
)";

const char* kStageLuminanceHlsl = R"(
        if ((k & TEXEL_MODE) == 7) t$i *= bumplum[$i].x * Source(k >> TEXEL_SOURCE).r + bumplum[$i].y;
)";

const char* kStageUnsampledHlsl = R"(
    } else {
        t$i = k & TEXEL_COORDS ? coord$i : 0;
    }
    if (k & TEXEL_CLIPS) kill = kill || Clipped(k, coord$i);
)";

const char* kStageKillHlsl = R"(
    if (DISCARDS && (k & TEXEL_KILL)) kill = kill || t$i.a == 0;
)";

std::string ForStage(std::string s, uint32_t stage) {
    auto fill = [&](const char* at, char with) {
        for (size_t p = 0; (p = s.find(at, p)) != std::string::npos;) s.replace(p, 2, 1, with);
    };
    fill("$i", char('0' + stage));
    fill("$c", "xyzw"[stage]);
    return s;
}

std::string TexturesHlsl(const std::array<StageKind, 4>& kinds) {
    constexpr const char* kTypes[] = {"Texture2D", "Texture3D", "TextureCube", "Texture2D<float>"};
    std::string s;
    for (uint32_t i = 0; i < 4; i++) {
        const char* sampler = kinds[i] == StageKind::Shadow ? "SamplerComparisonState" : "SamplerState";
        std::string texture = std::string(kTypes[size_t(kinds[i])]) + " tex$i : register(t$i);\n";
        s += ForStage(texture + sampler + " smp$i : register(s$i);\n", i);
    }
    return s;
}

std::string TextureStagesHlsl(const StandInPixelKey& key) {
    constexpr const char* kUv = "        at.xy = TexUv(k, at.xy, texsize[$i], rtshift.$c, rtsides.$c);\n";
    constexpr const char* kTap = "        t$i = tex$i.Sample(smp$i, at.xy);\n";
    constexpr const char* kTapAt = "        t$i = tex$i.Sample(smp$i, at);\n";
    constexpr const char* kTapWide =
        "        if (k & TEXEL_WIDE) t$i = spreadtap(tex$i, smp$i, at.xy, spread[$i], 1);\n"
        "        else\n    ";
    constexpr const char* kTapShadow =
        "        t$i = shadow(tex$i, smp$i, at.xy, at.z, int(k >> TEXEL_SHADOW & 3), o.pos.xy, texsize[$i].xy);\n";
    const char* dependents[] = {"", "", kStage2DependentHlsl, kStage3DependentHlsl};
    std::string s;
    for (uint32_t i = 0; i < (key.any ? 4 : kPlainTextures); i++) {
        bool flat = key.kinds[i] == StageKind::Flat, shadow = key.kinds[i] == StageKind::Shadow;
        std::string sample = kStageSampleHlsl;
        if (i && key.any) sample += std::string(kStageDependentHlsl) + dependents[i] + "        }\n";
        if (flat || shadow) sample += kUv;
        if (flat && key.any) sample += kTapWide;
        sample += flat ? kTap : shadow ? kTapShadow : kTapAt;
        if (i && key.any) sample += kStageLuminanceHlsl;
        std::string stage = "    k = textures.$c;\n";
        if (key.any) {
            stage += std::string("    if (k & TEXEL_MODE) {\n") + kStageCoordHlsl + (i ? kStageDotsHlsl : "") +
                     "    if (k & TEXEL_SAMPLED) {\n" + sample + kStageUnsampledHlsl;
        } else {
            stage += std::string("    if (k & TEXEL_SAMPLED) {\n") + kStageCoordHlsl + sample + "    }\n";
        }
        s += ForStage(stage + kStageKillHlsl + (key.any ? "    }\n" : ""), i);
    }
    return s;
}

std::string SumsHlsl() {
    std::string s = "    Combine(0);\n";
    for (uint32_t n = 1; n < kPlainSums; n++) {
        std::string at = std::to_string(n);
        s += "    if (pixel.y > " + at + ") {\n    Combine(" + at + ");\n";
    }
    return s + "    " + std::string(kPlainSums - 1, '}') + "\n";
}

uint32_t CombinerTextureMode(const PixelKey& pk, uint32_t stage) { return (pk.tex_modes >> (stage * 5)) & 0x1F; }

bool KillsInMode(uint32_t mode) {
    return mode != 0 && mode != 4 && mode != kModeClipPlane && mode != 0xA && mode != 0x11;
}

bool Samples(uint32_t mode) { return KillsInMode(mode) && mode != 8 && mode <= 0x10; }

uint32_t FixedStages(const PixelKey& pk) {
    uint32_t stages = 0;
    while (stages < 4 && pk.ff[stages][0] > 1) stages++;
    return stages;
}

bool KillsByAlpha(const PixelKey& pk, uint32_t stage) {
    if (!((pk.alphakill >> stage) & 1)) return false;
    if (pk.programmable) return KillsInMode(CombinerTextureMode(pk, stage));
    return stage < FixedStages(pk) && pk.tex[stage].kind != kTexNone;
}

uint32_t Field(const uint32_t* instruction, int word, int bit, int length) {
    return (instruction[word] >> bit) & ((1u << length) - 1);
}

uint32_t WriteTo(uint32_t reg, uint32_t mask) { return reg << kWriteShift | mask << kWriteMaskShift; }

uint32_t ReadFrom(uint32_t reg) { return reg | kSwizzleXyzw << kOperandSwizzleShift; }

uint32_t DecodeOperand(const uint32_t* k, uint32_t mux, uint32_t temp, uint32_t swizzle, uint32_t negate) {
    uint32_t operand = swizzle << kOperandSwizzleShift | (negate ? kOperandNegate : 0);
    if (mux == 1) return operand | std::min<uint32_t>(temp, kRegDiscarded);
    if (mux == 2) return operand | (kRegInput + Field(k, 1, 9, 4));
    return operand | Field(k, 1, 13, 8) | kOperandConstant | (Field(k, 3, 1, 1) ? kOperandRelative : 0);
}

std::optional<uint32_t> OutputRegister(uint32_t address) {
    if (address == 0) return kRegPosition;
    if (address >= 3 && address <= 12) return kRegDiffuse + address - 3;
    return std::nullopt;
}

uint32_t ReadOperands(uint32_t mac, uint32_t ilu) {
    bool second = mac && mac != kMacMov && mac != kMacAdd && mac != kMacArl && mac != kMacScreenPosition;
    bool third = mac == kMacAdd || mac == kMacMad || ilu;
    return (mac ? kReadsX : 0) | (second ? kReadsY : 0) | (third ? kReadsZ : 0);
}

bool ReadsInput(const uint32_t (&k)[4]) {
    auto input = [&](uint32_t reads, uint32_t operand) {
        return (k[0] & reads) && !(operand & kOperandConstant) && (operand & 0xFF) >= kRegInput;
    };
    return input(kReadsX, k[1]) || input(kReadsY, k[2]) || input(kReadsZ, k[3]);
}

void DecodeInstruction(const uint32_t* k, uint32_t clip, uint32_t (&out)[4]) {
    uint32_t mac = Field(k, 1, 21, 4), ilu = Field(k, 1, 25, 3);
    uint32_t swizzle = Field(k, 2, 2, 8);
    bool scalar = ilu >= 2 && ilu <= 6;
    if (scalar) swizzle = (swizzle >> 6) * 0x55;
    out[0] = mac | ilu << kIluShift | clip | ReadOperands(mac, ilu);
    out[1] = DecodeOperand(k, Field(k, 2, 26, 2), Field(k, 2, 28, 4), Field(k, 1, 0, 8), Field(k, 1, 8, 1));
    out[2] = DecodeOperand(k, Field(k, 2, 11, 2), Field(k, 2, 13, 4), Field(k, 2, 17, 8), Field(k, 2, 25, 1));
    out[3] = DecodeOperand(k, Field(k, 3, 28, 2), Field(k, 2, 0, 2) << 2 | Field(k, 3, 30, 2), swizzle, Field(k, 2, 10, 1));

    bool mac_writes = mac && mac != kMacArl;
    uint32_t temp = Field(k, 3, 20, 4);
    uint32_t paired = mac ? 1 : temp;
    if (mac_writes && temp <= kRegPosition && !(ilu && temp == 1)) out[1] |= WriteTo(temp, Field(k, 3, 24, 4));
    if (ilu && paired <= kRegPosition) out[2] |= WriteTo(paired, Field(k, 3, 16, 4));
    uint32_t mask = Field(k, 3, 12, 4);
    bool from_ilu = Field(k, 3, 2, 1);
    std::optional<uint32_t> reg = OutputRegister(Field(k, 3, 3, 4));
    if (!Field(k, 3, 11, 1) || !reg || !(from_ilu ? ilu != 0 : mac_writes)) return;
    if (reg == kRegFog) mask = 0xF << (4 - std::popcount(mask)) & 0xF;
    out[0] |= from_ilu ? kOutFromIlu : 0;
    out[3] |= WriteTo(*reg, mask);
}

bool DecodeProgram(const std::vector<uint32_t>& program, StandInConstants& out) {
    std::optional<ClipRows> rows = SeparableClipRows(program);
    std::optional<uint32_t> fetched;
    uint32_t& count = out.vertex[1];
    for (uint32_t n = 0; n * 4 + 4 <= program.size(); n++) {
        const uint32_t* k = &program[n * 4];
        bool runs = Field(k, 1, 21, 4) || Field(k, 1, 25, 3);
        uint32_t clip = rows && rows->z == n ? kClipZ : rows && rows->w == n ? kClipW : 0;
        if (runs && count == std::size(out.program)) return false;
        if (runs) {
            uint32_t(&decoded)[4] = out.program[count++];
            DecodeInstruction(k, clip, decoded);
            uint32_t input = Field(k, 1, 9, 4);
            if (ReadsInput(decoded) && fetched != input) {
                decoded[0] |= kFetches | input << kFetchShift;
                fetched = input;
            }
        }
        if (Field(k, 3, 0, 1)) break;
    }
    return true;
}

void PretransformedProgram(const FixedKey& f, StandInConstants& out) {
    auto move = [&](uint32_t mac, uint32_t input, uint32_t to) {
        uint32_t* k = out.program[out.vertex[1]++];
        k[0] = mac | kReadsX | kFetches | input << kFetchShift;
        k[3] = ReadFrom(kRegDiscarded) | WriteTo(to, 0xF);
        k[1] = ReadFrom(kRegInput + input);
        k[2] = ReadFrom(kRegDiscarded);
    };
    move(kMacScreenPosition, kInPosition, kRegPosition);
    move(kMacMov, kInDiffuse, kRegDiffuse);
    move(kMacMov, kInSpecular, kRegSpecular);
    move(kMacMov, kInFog, kRegFog);
    move(kMacMov, kInDiffuse, kRegBackDiffuse);
    move(kMacMov, kInSpecular, kRegBackSpecular);
    for (uint32_t t = 0; t < 4; t++) move(kMacMov, kInCoord + (f.tex[t] & 3), kRegCoord + t);
}

uint32_t MaterialSource(const FixedKey& f, uint32_t field, uint16_t regs) {
    uint32_t source = (f.light >> (8 + field * 2)) & 3;
    bool supplied = (source == 1 && (regs >> 3) & 1) || (source == 2 && (regs >> 4) & 1);
    return supplied ? source : 0;
}

uint32_t FixedCoords(uint32_t key) {
    uint32_t gen = (key >> 4) & 7, count = (key >> 8) & 7, size = (key >> 12) & 7;
    uint32_t source = kCoordSet;
    if (gen >= kCoordNormal && gen <= kCoordReflection) source = gen;
    else if ((gen || count) && size >= 1 && size <= 3) source = kCoordSet1 + size - 1;
    uint32_t k = (key & 3) | source << kCoordSourceShift;
    if (!count) return k;
    k |= kCoordTransform | (std::min<uint32_t>(count, 4) - 1) << kCoordLastShift;
    return k | (key & 0x800 ? kCoordProjected : 0) | (count >= 3 ? kCoordThird : 0);
}

uint32_t FixedInputs(const StandInConstants& k) {
    uint32_t inputs = 1u << kInPosition;
    bool lit = k.vertex[2] & 1;
    if (lit) inputs |= 1u << kInNormal;
    else inputs |= 1u << kInDiffuse | 1u << kInSpecular;
    for (uint32_t source : k.material)
        if (lit && source) inputs |= 1u << (kInNormal + source);
    for (uint32_t coords : k.coords) {
        uint32_t source = (coords >> kCoordSourceShift) & 7;
        bool generated = source >= kCoordNormal && source <= kCoordReflection;
        if (!generated) inputs |= 1u << (kInCoord + (coords & 3));
        else if (source != kCoordPosition) inputs |= 1u << kInNormal;
    }
    return inputs;
}

struct HostRead {
    uint32_t read;
    uint32_t lanes;
    uint32_t words;
};

std::optional<HostRead> ReadOf(uint32_t format, uint32_t decode) {
    switch (format) {
        case DXGI_FORMAT_R32_FLOAT: return HostRead{kReadFloat, 1, 1};
        case DXGI_FORMAT_R32G32_FLOAT: return HostRead{kReadFloat, 2, 2};
        case DXGI_FORMAT_R32G32B32_FLOAT:
            return decode == kDecodeFloat2H ? HostRead{kReadFloat2H, 4, 3} : HostRead{kReadFloat, 3, 3};
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return HostRead{kReadFloat, 4, 4};
        case DXGI_FORMAT_B8G8R8A8_UNORM: return HostRead{kReadBgra8, 4, 1};
        case DXGI_FORMAT_R8_UNORM: return HostRead{kReadUnorm8, 1, 1};
        case DXGI_FORMAT_R8G8_UNORM: return HostRead{kReadUnorm8, 2, 1};
        case DXGI_FORMAT_R8G8B8A8_UNORM: return HostRead{kReadUnorm8, decode == kDecodeW1 ? 3u : 4u, 1};
        case DXGI_FORMAT_R16_SNORM: return HostRead{kReadSnorm16, 1, 1};
        case DXGI_FORMAT_R16G16_SNORM: return HostRead{kReadSnorm16, 2, 1};
        case DXGI_FORMAT_R16G16B16A16_SNORM: return HostRead{kReadSnorm16, decode == kDecodeW1 ? 3u : 4u, 2};
        case DXGI_FORMAT_R16_SINT: return HostRead{kReadSint16, 1, 1};
        case DXGI_FORMAT_R16G16_SINT: return HostRead{kReadSint16, 2, 1};
        case DXGI_FORMAT_R16G16B16A16_SINT: return HostRead{kReadSint16, decode == kDecodeIntW1 ? 3u : 4u, 2};
        case DXGI_FORMAT_R32_UINT: return HostRead{kReadPacked, 4, 1};
        default: return std::nullopt;
    }
}

uint32_t MissingInput(uint32_t reg, bool program) {
    if (reg == 3) return kReadFillRgb | kReadFillAlpha;
    bool zero = !program && (reg == 2 || reg == 4 || reg == 5);
    return zero ? 0 : kReadFillAlpha;
}

bool FillInputs(const Assembled& a, bool program, const StandInStreams& streams, StandInConstants& out) {
    for (uint32_t r = 0; r < 16; r++) {
        uint32_t(&in)[4] = out.inputs[r];
        if (!((a.regs >> r) & 1)) {
            in[2] = MissingInput(r, program);
            continue;
        }
        const VertexElement& e = a.elements[r];
        std::optional<HostRead> host = ReadOf(e.format, uint32_t(a.decode >> (r * 4)) & 15);
        if (!host) return false;
        in[0] = streams.offset[e.buffer] + e.offset;
        in[1] = streams.stride[e.buffer];
        in[2] = host->read | host->lanes << kReadLanesShift | host->words << kReadWordsShift | kReadFillAlpha;
    }
    return true;
}

bool FillVertex(const State& s, const Assembled& a, const DrawShaders& sh, const StandInStreams& streams,
                StandInConstants& out) {
    if (!FillInputs(a, sh.prog, streams, out)) return false;
    if (sh.prog) return DecodeProgram(s.vs->program, out);
    if (a.pretransformed) {
        PretransformedProgram(sh.fk, out);
        return true;
    }
    out.vertex[0] = 1;
    out.vertex[2] = sh.fk.light;
    out.vertex[3] = sh.fk.types;
    for (uint32_t i = 0; i < 4; i++) {
        out.material[i] = MaterialSource(sh.fk, i, a.regs);
        out.coords[i] = FixedCoords(sh.fk.tex[i]);
    }
    out.vertex[1] = FixedInputs(out);
    return true;
}

struct TextureStage {
    uint32_t mode;
    uint32_t source = 0, dot = 0, next_source = 0, next_dot = 0;
};

bool TakesDotProduct(uint32_t mode) { return (mode >= 9 && mode <= 0xE) || mode == 0x11; }

bool FollowsItsSources(const TextureStage& t, uint32_t stage, const bool (&dotted)[4]) {
    bool reads_source = TakesDotProduct(t.mode) || t.mode == 6 || t.mode == 7 || t.mode == 0xF || t.mode == 0x10;
    if (reads_source && t.source >= stage) return false;
    if (t.mode == 9) return dotted[stage - 1];
    if (t.mode == 0xB) return stage == 2 && dotted[1] && t.next_source < stage;
    if (t.mode >= 0xC && t.mode <= 0xE) return stage == 3 && dotted[1] && dotted[2];
    return true;
}

uint32_t TextureWord(const TextureStage& t, const TexInfo& info) {
    uint32_t k = t.mode | t.source << kTexelSourceShift | t.dot << kTexelDotShift | t.next_source << kTexelNextSourceShift |
                 t.next_dot << kTexelNextDotShift | uint32_t(info.shadow) << kTexelShadowShift;
    if (Samples(t.mode)) k |= kTexelSampled;
    if (Samples(t.mode) && t.mode >= 6) k |= kTexelDependent;
    if (t.mode == 1 || t.mode == 2) k |= kTexelDivided;
    if (TakesDotProduct(t.mode)) k |= kTexelDots;
    if (t.mode == 4) k |= kTexelCoords;
    if (info.rect) k |= kTexelRect;
    if (info.flags & kTexTarget) k |= kTexelTarget;
    if (info.flags & kTexWide) k |= kTexelWide;
    if (info.kind == kTexCube) k |= kTexelCube;
    return k;
}

uint32_t DotMap(uint32_t map) { return map <= 3 ? map : 0; }

bool FillCombinerTextures(const PixelKey& pk, StandInConstants& out) {
    bool dotted[4] = {};
    for (uint32_t i = 0; i < 4; i++) {
        TextureStage t{CombinerTextureMode(pk, i)};
        if (i) t.dot = DotMap((pk.dot_mapping >> ((i - 1) * 4)) & 0xF);
        if (i >= 2) t.source = (pk.input_texture >> (8 + i * 4)) & 0xF;
        t.next_dot = DotMap((pk.dot_mapping >> 8) & 0xF);
        t.next_source = (pk.input_texture >> 20) & 0xF;
        if (!FollowsItsSources(t, i, dotted)) return false;
        dotted[i] = TakesDotProduct(t.mode);
        t.source &= 3;
        t.next_source &= 3;
        out.textures[i] = TextureWord(t, pk.tex[i]) | (KillsByAlpha(pk, i) ? kTexelKill : 0);
        uint32_t planes = (pk.compare_mode >> (i * 4)) & 0xF;
        if (t.mode == kModeClipPlane) out.textures[i] |= kTexelClips | planes << kTexelPlanesShift;
    }
    return true;
}

constexpr float kUnbounded = 1e30f;

struct Range {
    float low, high;
};

Range operator*(const Range& x, const Range& y) {
    auto [low, high] = std::minmax({x.low * y.low, x.low * y.high, x.high * y.low, x.high * y.high});
    return {low, high};
}

Range operator+(const Range& x, const Range& y) { return {x.low + y.low, x.high + y.high}; }

struct Mapping {
    float low, high, scale, offset;
};
constexpr Mapping kAsIs = {-kUnbounded, kUnbounded, 1, 0};
constexpr Mapping kComplement = {-kUnbounded, kUnbounded, -1, 1};

using Color3 = std::array<float, 3>;

struct Factor {
    Pick pick = kPickNothing;
    bool alpha = false, clamps = false;
    float low = -kUnbounded, scale = 0;
    Color3 offset{};
    Range range{};
};

Factor Constant(const Color3& c) {
    auto [low, high] = std::minmax({c[0], c[1], c[2]});
    return {.offset = c, .range = {low, high}};
}

Factor Constant(float v) { return Constant({v, v, v}); }

bool IsConstant(const Factor& x, float v) { return x.pick == kPickNothing && x.range.low == v && x.range.high == v; }
bool IsZero(const Factor& x) { return IsConstant(x, 0); }
bool IsOne(const Factor& x) { return IsConstant(x, 1); }

bool IsUnchanged(const Factor& x, Pick pick, bool alpha) {
    return x.pick == pick && x.alpha == alpha && !x.clamps && x.low == -kUnbounded && x.scale == 1 && x.offset == Color3{};
}

Factor Scaled(Factor x, float scale, float offset) {
    x.scale *= scale;
    for (float& f : x.offset) f = f * scale + offset;
    x.range = x.range * Range{scale, scale} + Range{offset, offset};
    return x;
}

Factor Inverted(const Factor& x) { return Scaled(x, -1, 1); }

struct Half {
    Pick pick;
    bool alpha = false;
    std::optional<Color3> constant = std::nullopt;
    Range range = {0, 1};
};

Half ConstantHalf(const Color3& c) {
    auto [low, high] = std::minmax({c[0], c[1], c[2]});
    return {.pick = kPickNothing, .constant = c, .range = {low, high}};
}

Half ConstantHalf(float v) { return ConstantHalf(Color3{v, v, v}); }

Factor Read(const Half& h, const Mapping& m) {
    auto map = [&](float v) { return std::clamp(v, m.low, m.high) * m.scale + m.offset; };
    auto [low, high] = std::minmax({map(h.range.low), map(h.range.high)});
    if (h.constant) {
        const Color3& c = *h.constant;
        return {.offset = {map(c[0]), map(c[1]), map(c[2])}, .range = {low, high}};
    }
    return {.pick = h.pick, .alpha = h.alpha, .clamps = h.range.high > m.high,
            .low = h.range.low < m.low ? m.low : -kUnbounded, .scale = m.scale, .offset = {m.offset, m.offset, m.offset},
            .range = {low, high}};
}

struct HalfStage {
    Factor a = Constant(0), b = Constant(0), c = Constant(0), d = Constant(0);
    float scale = 1, offset = 0;
    std::optional<Pick> target = std::nullopt;

    bool AddsCd() const { return !IsZero(c) && !IsZero(d); }
    Range Result() const { return a.range * b.range + c.range * d.range + Range{offset, offset}; }
};

HalfStage Simplified(HalfStage h) {
    h.a = Scaled(h.a, h.scale, 0);
    h.c = Scaled(h.c, h.scale, 0);
    h.scale = 1;
    if (!h.AddsCd()) h.c = h.d = Constant(0);
    if (IsZero(h.a) || IsZero(h.b)) {
        h.a = std::exchange(h.c, Constant(0));
        h.b = std::exchange(h.d, Constant(0));
    }
    return h;
}

bool IsCopyOf(const HalfStage& h, Pick pick, bool alpha) {
    auto is_register = [&](const Factor& x) { return IsUnchanged(x, pick, alpha); };
    return h.offset == 0 && !h.AddsCd() && ((is_register(h.a) && IsOne(h.b)) || (is_register(h.b) && IsOne(h.a)));
}

constexpr Pick kFirstSlots[] = {kPickT0, kPickT1, kPickR1, kPickR0};
constexpr Pick kSecondSlots[] = {kPickR0, kPickV0, kPickT0, kPickT1};
constexpr uint32_t kFirstConstantSlot = 2;
constexpr uint32_t kSecondConstantSlot = 0;

std::optional<uint32_t> SlotOf(const Factor& rgb, const Factor& alpha, bool second) {
    bool limited = rgb.clamps || alpha.clamps || rgb.low != -kUnbounded || alpha.low != -kUnbounded;
    if (limited || (alpha.pick != kPickNothing && !alpha.alpha)) return std::nullopt;
    Pick pick = rgb.pick != kPickNothing ? rgb.pick : alpha.pick;
    if (pick == kPickNothing) return second ? kSecondConstantSlot : kFirstConstantSlot;
    if (alpha.pick != kPickNothing && alpha.pick != pick) return std::nullopt;
    const auto& slots = second ? kSecondSlots : kFirstSlots;
    const Pick* at = std::find(std::begin(slots), std::end(slots), pick);
    if (at == std::end(slots)) return std::nullopt;
    return uint32_t(at - slots) | (rgb.pick != kPickNothing && rgb.alpha ? kSlotAlpha : 0);
}

std::optional<uint32_t> ArrangeProduct(Factor& rgb_first, Factor& rgb_second, Factor& alpha_first, Factor& alpha_second) {
    for (int order = 0; order < 4; order++) {
        std::optional<uint32_t> first = SlotOf(rgb_first, alpha_first, false);
        std::optional<uint32_t> second = SlotOf(rgb_second, alpha_second, true);
        if (first && second) return *first | *second << kSlotBits;
        std::swap(rgb_first, rgb_second);
        if (order & 1) std::swap(alpha_first, alpha_second);
    }
    return std::nullopt;
}

uint32_t PickByte(const Factor& x) {
    return x.pick | (x.alpha ? kPickAlpha : 0) | (x.clamps ? kPickClamps : 0);
}

void FillRgb(const Factor& x, StandInFactor& out) {
    std::copy(x.offset.begin(), x.offset.end(), out.offset);
    out.scale[0] = x.scale;
    out.low[0] = x.low;
}

void FillAlpha(const Factor& x, StandInFactor& out) {
    out.offset[3] = x.offset[0];
    out.scale[1] = x.scale;
    out.low[1] = x.low;
}

uint32_t WriteWord(std::optional<Pick> target, uint32_t at, bool blue = false) {
    return target ? (*target | kWriteUsed | (blue ? kWriteBlue : 0)) << (at * kWriteBits) : 0;
}

void FillStage(const HalfStage& rgb, const HalfStage& alpha, float low, StandInStage& out) {
    const Factor* factors[4][2] = {{&rgb.a, &alpha.a}, {&rgb.b, &alpha.b}, {&rgb.c, &alpha.c}, {&rgb.d, &alpha.d}};
    for (uint32_t i = 0; i < 4; i++) {
        out.k[1] |= PickByte(*factors[i][0]) << (i * 8);
        out.k[2] |= PickByte(*factors[i][1]) << (i * 8);
        FillRgb(*factors[i][0], out.factors[i]);
        FillAlpha(*factors[i][1], out.factors[i]);
    }
    out.offset[0] = rgb.offset;
    out.offset[1] = alpha.offset;
    out.offset[2] = low;
}

bool IsR(std::optional<Pick> target) { return !target || *target == kPickR0 || *target == kPickR1; }

struct PixelState {
    DrawConstants dc{};
    bool specular = true, fog = true, known = false;

    Half Color(const float* c, bool alpha) const {
        Half h = ConstantHalf(alpha ? Color3{c[3], c[3], c[3]} : Color3{c[0], c[1], c[2]});
        if (!known) h.range = {0, 1};
        return h;
    }
};

class Stages {
   public:
    Stages(StandInConstants& out, const PixelState& s) : out_(out) {
        for (uint32_t i = 0; i < kRegisters; i++) registers_[i] = {Half{Pick(i)}, Half{Pick(i), true}};
        SetConstant(kPickR1, 0, 0);
        constexpr float kNoSpecular[4] = {0, 0, 0, 1};
        if (!s.specular) registers_[kPickV1] = {s.Color(kNoSpecular, false), s.Color(kNoSpecular, true)};
    }

    void SetConstant(Pick pick, float rgb, float alpha) { registers_[pick] = {ConstantHalf(rgb), ConstantHalf(alpha)}; }
    void SetUnbounded(Pick pick) {
        for (Half& h : registers_[pick]) h.range = {-kUnbounded, kUnbounded};
    }
    void StartR0(const Half& rgb, const Half& alpha) { registers_[kPickR0] = {rgb, alpha}; }
    const Half& Get(Pick pick, bool alpha) const { return registers_[pick][alpha]; }
    uint32_t Count() const { return out_.pixel[1]; }
    bool Any() const { return any_ || Count() > kPlainSums; }
    void UseAny() { any_ = true; }

    void AddSum(HalfStage rgb, HalfStage alpha, float low, bool dot = false) {
        rgb = Simplified(rgb);
        alpha = Simplified(alpha);
        if (!dot && Keeps(rgb, false, low) && Keeps(alpha, true, low)) return;
        std::optional<uint32_t> ab = ArrangeProduct(rgb.a, rgb.b, alpha.a, alpha.b);
        std::optional<uint32_t> cd = ArrangeProduct(rgb.c, rgb.d, alpha.c, alpha.d);
        StandInStage& s = out_.stages[out_.pixel[1]++];
        FillStage(rgb, alpha, low, s);
        s.k[3] = WriteWord(rgb.target, 2) | WriteWord(alpha.target, 5);
        if (rgb.target) s.k[0] |= *rgb.target == kPickR1 ? kStageR1Rgb : kStageR0Rgb;
        if (alpha.target) s.k[0] |= *alpha.target == kPickR1 ? kStageR1Alpha : kStageR0Alpha;
        if (rgb.AddsCd() || alpha.AddsCd()) s.k[0] |= kStageAddsCd;
        if (dot) s.k[0] |= kStageAbDot;
        if (ab && cd) s.k[0] |= (*ab | *cd << (2 * kSlotBits)) << kStageSlotsShift;
        if (!ab || !cd || dot || !IsR(rgb.target) || !IsR(alpha.target)) {
            s.k[0] |= kStageAny;
            UseAny();
        }
        auto clamped = [&](const Range& r) { return Range{std::clamp(r.low, low, 1.0f), std::clamp(r.high, low, 1.0f)}; };
        if (rgb.target) Written(*rgb.target, false, dot ? Range{low, 1} : clamped(rgb.Result()));
        if (alpha.target) Written(*alpha.target, true, clamped(alpha.Result()));
    }

    void AddSplit(HalfStage rgb, HalfStage alpha, uint32_t flags, uint32_t writes) {
        for (HalfStage* h : {&rgb, &alpha}) {
            h->a = Scaled(h->a, h->scale, 0);
            h->c = Scaled(h->c, h->scale, 0);
        }
        StandInStage& s = out_.stages[out_.pixel[1]++];
        FillStage(rgb, alpha, -1, s);
        s.k[0] = flags | kStageAny;
        s.k[3] = writes;
        UseAny();
        for (uint32_t i = 0; i < 6; i++) {
            uint32_t w = writes >> (i * kWriteBits);
            if (w & kWriteUsed) Written(Pick(w & 7), i >= 3, {-1, 1});
            if (w & kWriteBlue) Written(Pick(w & 7), true, {-1, 1});
        }
    }

    void FinishR0() {
        const Half &rgb = Get(kPickR0, false), &alpha = Get(kPickR0, true);
        bool rgb_starts = !rgb.constant && rgb.pick != kPickR0, alpha_starts = alpha.constant || alpha.pick != kPickR0;
        if (alpha_starts && !alpha.constant && (alpha.range.low < 0 || alpha.range.high > 1)) return UseAny();
        auto copy = [](const Half& h, bool starts) {
            return starts ? HalfStage{.a = Read(h, kAsIs), .b = Constant(1), .target = kPickR0} : HalfStage{};
        };
        AddSum(copy(rgb, rgb_starts), copy(alpha, alpha_starts), 0);
    }

   private:
    bool Keeps(const HalfStage& h, bool alpha, float low) const {
        if (!h.target) return true;
        return IsCopyOf(h, *h.target, alpha) && h.Result().low >= low && h.Result().high <= 1;
    }
    void Written(Pick pick, bool alpha, const Range& range) {
        Half& start = registers_[kPickR0][1];
        if (pick != kPickR0 && start.pick == pick && start.alpha == alpha && !start.constant) start.pick = kPickR0;
        registers_[pick][alpha] = {pick, alpha, std::nullopt, range};
    }

    StandInConstants& out_;
    std::array<std::array<Half, 2>, kRegisters> registers_;
    bool any_ = false;
};

std::optional<Pick> PickOf(uint32_t reg) {
    switch (reg) {
        case 4: return kPickV0;
        case 5: return kPickV1;
        case 8: return kPickT0;
        case 9: return kPickT1;
        case 10: return kPickT2;
        case 11: return kPickT3;
        case 12: return kPickR0;
        case 13: return kPickR1;
        default: return std::nullopt;
    }
}

struct StageColors {
    const PixelState& state;
    uint32_t c0, c1;
};

constexpr uint32_t kInputAlpha = 0x10;

Half InputHalf(const Stages& stages, const StageColors& colors, uint32_t input) {
    constexpr Range kSumRange = {-2, 4};
    uint32_t reg = input & 0xF;
    bool alpha = input & kInputAlpha;
    if (std::optional<Pick> pick = PickOf(reg)) return stages.Get(*pick, alpha);
    if (reg == 3) return {kPickFog, alpha};
    if (reg == 14 && !alpha) return {.pick = kPickSum, .range = kSumRange};
    if (reg == 15 && !alpha) return {.pick = kPickProduct, .range = {-kUnbounded, kUnbounded}};
    if (reg == 1 || reg == 2) return colors.state.Color(colors.state.dc.pc[reg == 1 ? colors.c0 : colors.c1], alpha);
    return ConstantHalf(0);
}

Factor ReadInput(const Stages& stages, const StageColors& colors, uint32_t input, bool alpha) {
    constexpr Mapping kMappings[8] = {{0, kUnbounded, 1, 0},     {0, 1, -1, 1},
                                      {0, kUnbounded, 2, -1},    {0, kUnbounded, -2, 1},
                                      {0, kUnbounded, 1, -0.5f}, {0, kUnbounded, -1, 0.5f},
                                      kAsIs,                     {-kUnbounded, kUnbounded, -1, 0}};
    Half h = InputHalf(stages, colors, input);
    if (alpha && h.constant) {
        float blue = (*h.constant)[2];
        h.constant = {blue, blue, blue};
        if (colors.state.known) h.range = {blue, blue};
    }
    return Read(h, kMappings[(input >> 5) & 7]);
}

struct CombinerOutputs {
    std::optional<Pick> ab, cd, sum;
    bool ab_dot, cd_dot, mux, cd_blue, ab_blue;
    float scale, offset;

    int Writes() const { return ab.has_value() + cd.has_value() + sum.has_value(); }
    bool Plain() const {
        bool dot = (ab_dot && (ab || sum)) || (cd_dot && (cd || sum));
        return !dot && !(mux && sum) && !(ab && ab_blue) && !(cd && cd_blue);
    }
};

CombinerOutputs ReadOutputs(uint32_t output) {
    constexpr float kOutputMap[8][2] = {{1, 0}, {1, -0.5f}, {2, 0}, {2, -1}, {4, 0}, {1, 0}, {0.5f, 0}, {1, 0}};
    const float* map = kOutputMap[(output >> 15) & 7];
    return {.ab = PickOf((output >> 4) & 0xF), .cd = PickOf(output & 0xF), .sum = PickOf((output >> 8) & 0xF),
            .ab_dot = (output & 0x2000) != 0, .cd_dot = (output & 0x1000) != 0, .mux = (output & 0x4000) != 0,
            .cd_blue = (output & 0x40000) != 0, .ab_blue = (output & 0x80000) != 0, .scale = map[0], .offset = map[1]};
}

HalfStage OnlyAb(HalfStage h, const CombinerOutputs& o) {
    h.c = h.d = Constant(0);
    h.target = o.ab;
    return h;
}

HalfStage OnlyCd(HalfStage h, const CombinerOutputs& o) {
    h.a = std::exchange(h.c, Constant(0));
    h.b = std::exchange(h.d, Constant(0));
    h.target = o.cd;
    return h;
}

HalfStage OneWrite(HalfStage h, const CombinerOutputs& o) {
    if (!o.sum) return o.ab ? OnlyAb(h, o) : OnlyCd(h, o);
    h.target = o.sum;
    return h;
}

bool Touches(const HalfStage& later, const HalfStage& rgb, const HalfStage& alpha) {
    auto written = [&](const Factor& f) {
        return f.pick != kPickNothing && f.pick == (f.alpha ? alpha.target : rgb.target);
    };
    return later.target && (written(later.a) || written(later.b));
}

bool AddTwoWrites(const HalfStage& rgb, const CombinerOutputs& rgb_out, const HalfStage& alpha,
                  const CombinerOutputs& alpha_out, Stages& stages) {
    HalfStage ab[2] = {OnlyAb(rgb, rgb_out), OnlyAb(alpha, alpha_out)};
    HalfStage cd[2] = {OnlyCd(rgb, rgb_out), OnlyCd(alpha, alpha_out)};
    if (Touches(cd[0], ab[0], ab[1]) || Touches(cd[1], ab[0], ab[1])) return false;
    stages.AddSum(ab[0], ab[1], -1);
    stages.AddSum(cd[0], cd[1], -1);
    return true;
}

void AddCombiner(const PixelKey& pk, const PixelState& s, uint32_t stage, uint32_t left, Stages& stages) {
    constexpr uint32_t kRgbOnly = 0xC3000;
    CombinerOutputs rgb_out = ReadOutputs(pk.rgb_out[stage]), alpha_out = ReadOutputs(pk.a_out[stage] & ~kRgbOnly);
    StageColors colors{s, (pk.count >> 12) & 1 ? stage * 2 : 0, (pk.count >> 16) & 1 ? stage * 2 + 1 : 1};
    auto read = [&](uint32_t inputs, const CombinerOutputs& o, bool is_alpha) {
        auto factor = [&](uint32_t shift) { return ReadInput(stages, colors, (inputs >> shift) & 0xFF, is_alpha); };
        return HalfStage{factor(24), factor(16), factor(8), factor(0), o.scale, o.offset};
    };
    HalfStage rgb = read(pk.rgb_in[stage], rgb_out, false), alpha = read(pk.a_in[stage], alpha_out, true);
    if (rgb_out.Plain() && alpha_out.Plain()) {
        if (rgb_out.Writes() <= 1 && alpha_out.Writes() <= 1)
            return stages.AddSum(OneWrite(rgb, rgb_out), OneWrite(alpha, alpha_out), -1);
        bool fits = stages.Count() + left + 4 <= kStandInSums;
        if (fits && !rgb_out.sum && !alpha_out.sum && AddTwoWrites(rgb, rgb_out, alpha, alpha_out, stages)) return;
    }
    uint32_t flags = (rgb_out.ab_dot ? kStageAbDot : 0) | (rgb_out.cd_dot ? kStageCdDot : 0) |
                     (rgb_out.mux ? kStageMuxRgb : 0) | (alpha_out.mux ? kStageMuxAlpha : 0) |
                     ((pk.count >> 8) & 1 ? kStageMuxMsb : 0);
    uint32_t writes = WriteWord(rgb_out.ab, 0, rgb_out.ab_blue) | WriteWord(rgb_out.cd, 1, rgb_out.cd_blue) |
                      WriteWord(rgb_out.sum, 2) | WriteWord(alpha_out.ab, 3) | WriteWord(alpha_out.cd, 4) |
                      WriteWord(alpha_out.sum, 5);
    if (writes) stages.AddSplit(rgb, alpha, flags, writes);
}

struct FinalInputs {
    Factor a, b, c, d, e, f, g;
};

bool IsDerived(const Factor& x) { return x.pick == kPickSum || x.pick == kPickProduct; }

bool IsFogOf(const Factor& x, bool alpha) { return IsUnchanged(x, kPickFog, alpha); }

std::optional<HalfStage> FinalAsSum(FinalInputs in) {
    Factor one = Constant(1);
    if (IsDerived(in.b)) return std::nullopt;
    if (IsFogOf(in.a, true) && IsFogOf(in.c, false) && IsZero(in.d)) return HalfStage{in.b, one};
    if (!IsZero(in.a)) return std::nullopt;
    if (in.c.pick == kPickProduct) std::swap(in.c, in.d);
    if (IsDerived(in.c) || in.d.pick == kPickSum) return std::nullopt;
    if (in.d.pick != kPickProduct) return HalfStage{in.c, one, in.d, one};
    bool plain = in.d.scale == 1 && in.d.offset == Color3{};
    if (!plain || IsDerived(in.e) || IsDerived(in.f) || (in.e.range * in.f.range).low < 0) return std::nullopt;
    return HalfStage{in.c, one, in.e, in.f};
}

void FillFinalSums(const PixelKey& pk, const FinalInputs& in, StandInConstants& out) {
    out.pixel[0] |= kPixelFinal;
    if (pk.final_efg & 0x80) out.pixel[0] |= kPixelSumClamps;
    if (pk.final_efg & 0x40) out.pixel[0] |= kPixelSumInvertsV1;
    if (pk.final_efg & 0x20) out.pixel[0] |= kPixelSumInvertsR0;
    StandInStage &abcd = out.stages[kStandInSums], &efg = out.stages[kStandInSums + 1];
    const Factor* first[] = {&in.a, &in.b, &in.c, &in.d};
    const Factor* second[] = {&in.e, &in.f, &in.g};
    for (uint32_t i = 0; i < std::size(first); i++) {
        abcd.k[1] |= PickByte(*first[i]) << (i * 8);
        FillRgb(*first[i], abcd.factors[i]);
    }
    for (uint32_t i = 0; i < std::size(second); i++) {
        abcd.k[2] |= PickByte(*second[i]) << (i * 8);
        FillRgb(*second[i], efg.factors[i]);
    }
}

std::optional<uint32_t> AddedV1(const Factor& x, const Factor& y, bool keeps_r0_alpha) {
    bool first = IsUnchanged(x, kPickV1, false);
    if (!first && !IsUnchanged(y, kPickV1, false)) return std::nullopt;
    const Factor& by = first ? y : x;
    if (IsOne(by)) return kPixelAddsV1;
    if (IsUnchanged(by, kPickT0, true)) return kPixelAddsV1 | kPixelV1ByT0;
    if (IsUnchanged(by, kPickR0, true) && keeps_r0_alpha) return kPixelAddsV1 | kPixelV1ByR0;
    return std::nullopt;
}

void AddFinal(const PixelKey& pk, const PixelState& s, Stages& stages, StandInConstants& out) {
    StageColors colors{s, 16, 17};
    auto read = [&](uint32_t word, uint32_t shift, bool alpha) {
        return ReadInput(stages, colors, (word >> shift) & 0xFF, alpha);
    };
    FinalInputs in{read(pk.final_abcd, 24, false), read(pk.final_abcd, 16, false), read(pk.final_abcd, 8, false),
                   read(pk.final_abcd, 0, false),  read(pk.final_efg, 24, false),  read(pk.final_efg, 16, false),
                   read(pk.final_efg, 8, true)};
    bool alpha_fits = !IsDerived(in.g) && in.g.range.low >= 0 && in.g.range.high <= 1;
    std::optional<HalfStage> rgb = alpha_fits ? FinalAsSum(in) : std::nullopt;
    if (!rgb) {
        stages.UseAny();
        FillFinalSums(pk, in, out);
        return;
    }
    HalfStage alpha{.a = in.g, .b = Constant(1), .target = kPickR0};
    bool keeps_alpha = IsCopyOf(alpha, kPickR0, true);
    if (AddedV1(rgb->a, rgb->b, keeps_alpha)) {
        std::swap(rgb->a, rgb->c);
        std::swap(rgb->b, rgb->d);
    }
    if (std::optional<uint32_t> added = AddedV1(rgb->c, rgb->d, keeps_alpha)) {
        out.pixel[0] |= *added;
        rgb->c = rgb->d = Constant(0);
    }
    rgb->target = kPickR0;
    stages.AddSum(*rgb, alpha, 0);
    if (IsFogOf(in.a, true)) out.pixel[0] |= kPixelFogs;
}

Stages StartCombiners(const PixelKey& pk, const PixelState& s, StandInConstants& out) {
    Stages stages(out, s);
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t mode = CombinerTextureMode(pk, i);
        Pick pick = Pick(kPickT0 + i);
        if (mode == 4 || mode == 7) stages.SetUnbounded(pick);
        else if (!Samples(mode)) stages.SetConstant(pick, 0, mode ? 0 : 1);
    }
    bool sampled = CombinerTextureMode(pk, 0) != 0;
    if (sampled) out.pixel[0] |= kPixelTextureAlpha;
    stages.StartR0(ConstantHalf(0), sampled ? stages.Get(kPickT0, true) : ConstantHalf(1));
    return stages;
}

enum class Fit { None, Plain, Any };

bool NeedsAny(const StandInConstants& k) {
    constexpr uint32_t kRare = kTexelCoords | kTexelDependent | kTexelDots | kTexelClips | kTexelWide;
    bool more_textures = (k.textures[2] | k.textures[3]) & kTexelMode;
    return more_textures || ((k.textures[0] | k.textures[1]) & kRare) || (k.pixel[0] & kPixelTwoSided);
}

Fit FillCombiners(const PixelKey& pk, const PixelState& s, StandInConstants& out) {
    Stages stages = StartCombiners(pk, s, out);
    uint32_t count = std::min<uint32_t>(pk.count & 0xFF, 8);
    for (uint32_t i = 0; i < count; i++) AddCombiner(pk, s, i, count - i - 1, stages);
    if (pk.final_abcd || pk.final_efg) {
        AddFinal(pk, s, stages, out);
    } else {
        stages.FinishR0();
        out.pixel[0] |= kPixelFogs;
    }
    const Range& alpha = stages.Get(kPickR0, true).range;
    if (!s.fog && alpha.low >= 0 && alpha.high <= 1) out.pixel[0] &= ~kPixelFogs;
    if (!FillCombinerTextures(pk, out)) return Fit::None;
    return stages.Any() ? Fit::Any : Fit::Plain;
}

Factor StageArgument(const Stages& stages, uint32_t a, uint32_t stage, bool alpha, const PixelState& s) {
    alpha |= (a & kArgAlpha) != 0;
    auto half = [&]() -> Half {
        switch (a & 0xF) {
            case 0: return stages.Get(kPickV0, alpha);
            case 2: return stages.Get(Pick(kPickT0 + stage), alpha);
            case 3: return s.Color(s.dc.tfactor, alpha);
            case 4: return stages.Get(kPickV1, alpha);
            case 5: return stages.Get(kPickR1, alpha);
            default: return stages.Get(kPickR0, alpha);
        }
    };
    return Read(half(), a & kArgComplement ? kComplement : kAsIs);
}

HalfStage ReadStageOp(const Stages& stages, const uint32_t* f, uint32_t stage, bool alpha, const PixelState& s) {
    uint32_t op = f[0];
    auto arg = [&](uint32_t a) { return StageArgument(stages, a, stage, alpha, s); };
    Factor a1 = arg(f[1]), a2 = arg(f[2]), a0 = arg(f[3]), a1_alpha = arg(f[1] | kArgAlpha), one = Constant(1);
    auto blend = [&](const Factor& by) { return HalfStage{by, a1, Inverted(by), a2}; };
    if (alpha && op >= 18 && op <= 21) op = 2;
    switch (op) {
        case 2: return {a1, one};
        case 3: return {a2, one};
        case 4: return {a1, a2};
        case 5: return {.a = a1, .b = a2, .scale = 2};
        case 6: return {.a = a1, .b = a2, .scale = 4};
        case 7: return {a1, one, a2, one};
        case 8: return {a1, one, a2, one, 1, -0.5f};
        case 9: return {a1, one, a2, one, 2, -1};
        case 10: return {a1, one, a2, Constant(-1)};
        case 11: return {a1, one, a2, Inverted(a1)};
        case 12: return blend(arg(0 | kArgAlpha));
        case 13: return blend(arg(1 | kArgAlpha));
        case 14: return blend(arg(2 | kArgAlpha));
        case 15: return blend(arg(3 | kArgAlpha));
        case 16: return {a1, one, a2, arg(2 | kArgAlpha | kArgComplement)};
        case 18: return {a1, one, a2, a1_alpha};
        case 19: return {a1, a2, a1_alpha, one};
        case 20: return {a1, one, a2, Inverted(a1_alpha)};
        case 21: return {Inverted(a1), a2, a1_alpha, one};
        case 22: return {.a = Scaled(a1, 2, -1), .b = Scaled(a2, 2, -1), .offset = alpha ? 2.0f : 0.0f};
        case 23: return {a1, a2, a0, one};
        case 24: return blend(a0);
        default: return {arg(1), one};
    }
}

uint32_t FixedTextureWord(const PixelKey& pk, uint32_t stage) {
    const TexInfo& info = pk.tex[stage];
    if (info.kind == kTexNone) return 0;
    uint32_t mode = info.shadow ? 2 : info.kind == kTex2D && (pk.proj >> stage) & 1 ? 1 : 3;
    return TextureWord({mode}, info) | (KillsByAlpha(pk, stage) ? kTexelKill : 0);
}

Fit FillFixedStages(const PixelKey& pk, const PixelState& s, StandInConstants& out) {
    Stages stages(out, s);
    stages.StartR0(stages.Get(kPickV0, false), stages.Get(kPickV0, true));
    for (uint32_t i = 0; i < FixedStages(pk); i++) {
        const uint32_t* f = pk.ff[i];
        out.textures[i] = FixedTextureWord(pk, i);
        if (pk.tex[i].kind == kTexNone) stages.SetConstant(Pick(kPickT0 + i), 1, 1);
        HalfStage rgb = ReadStageOp(stages, f, i, false, s), alpha = ReadStageOp(stages, f + 4, i, true, s);
        rgb.target = alpha.target = f[8] == 5 ? kPickR1 : kPickR0;
        stages.AddSum(rgb, alpha, 0, f[0] == 22);
    }
    stages.FinishR0();
    if (s.specular) out.pixel[0] |= kPixelAddsV1;
    if (s.fog) out.pixel[0] |= kPixelFogs;
    return stages.Any() ? Fit::Any : Fit::Plain;
}

Fit FillPixel(const PixelKey& pk, const PixelState& s, StandInConstants& out) {
    if (pk.two_sided) out.pixel[0] |= kPixelTwoSided;
    if (pk.alphatest) out.pixel[0] |= kPixelAlphaTest;
    if (pk.quad) out.pixel[0] |= kPixelQuad;
    Fit fit = pk.programmable ? FillCombiners(pk, s, out) : FillFixedStages(pk, s, out);
    return fit == Fit::Plain && NeedsAny(out) ? Fit::Any : fit;
}

PixelState StateOf(const State& s, bool vertex_program) {
    PixelState p{.specular = s.rs[kRsSpecularEnable] != 0, .known = true};
    FillCombinerConstants(s, p.dc);
    FillFogConstants(s, vertex_program, p.dc);
    p.fog = p.dc.fog[3] != 0;
    return p;
}

}  // namespace

std::string StandInVertexHlsl() {
    HlslParts parts = SharedHlsl();
    std::string vertices =
        "ByteAddressBuffer vertices : register(t" + std::to_string(kStandInVertexBinding - kSpirvTextureBinding) + ");\n";
    std::string s = Defines(kVertexNumbers, std::size(kVertexNumbers)) + parts.common + kConstantsHlsl + vertices +
                    parts.vertex_helpers + parts.unpack_np3 + kVertexReadHlsl + kVertexProgramHlsl + kFixedTransformHlsl +
                    parts.fixed_epilogue + kVertexMainHlsl + parts.vertex_epilogue;
    return QuadHlsl(ReversedDepthHlsl(std::move(s)));
}

std::string StandInPixelHlsl(const StandInPixelKey& key) {
    HlslParts parts = SharedHlsl();
    std::string discards = std::string("#define DISCARDS ") + (key.discards ? "true" : "false") + "\n";
    std::string sums = key.any ? kAnyTailHlsl : kPlainHeadHlsl + SumsHlsl() + kPlainTailHlsl;
    return QuadHlsl(Defines(kPixelNumbers, std::size(kPixelNumbers)) + discards + parts.common + kConstantsHlsl +
                    parts.pixel_helpers + TexturesHlsl(key.kinds) + kTexelHlsl + kSumHlsl + (key.any ? kAnyHlsl : "") +
                    kPixelHeadHlsl + (key.any ? kAnyStartHlsl : "") + TextureStagesHlsl(key) + sums + kPixelEndHlsl);
}

StandInPixelKey MakeStandInPixelKey(const PixelKey& pk) {
    StandInPixelKey key;
    StandInConstants unused{};
    key.any = FillPixel(pk, {}, unused) != Fit::Plain;
    key.discards = pk.alphatest != 0;
    for (uint32_t i = 0; i < 4; i++) {
        const TexInfo& t = pk.tex[i];
        if (t.shadow) key.kinds[i] = StageKind::Shadow;
        else if (t.kind == kTex3D) key.kinds[i] = StageKind::Volume;
        else if (t.kind == kTexCube) key.kinds[i] = StageKind::Cube;
        bool clips = pk.programmable && CombinerTextureMode(pk, i) == kModeClipPlane;
        key.discards |= clips || KillsByAlpha(pk, i);
    }
    return key;
}

StandInKey MakeStandInKey(const PsoKey& k, const StandInPixelKey& pixel) {
    StandInKey r;
    r.topology = k.topo;
    r.depth = k.has_ds != 0;
    r.pixel = pixel;
    if (!k.has_rt) return r;
    r.color_format = k.rtfmt;
    r.write_mask = k.wmask;
    bool replaces = k.src == kBlendOne && k.dst == kBlendZero && k.op == kBlendAdd;
    if (!k.wmask || !k.blend || replaces) return r;
    r.blend = true;
    r.src = k.src;
    r.dst = k.dst;
    r.op = k.op;
    return r;
}

std::vector<StandInKey> CommonStandIns() {
    struct Output {
        bool color;
        bool depth;
        uint32_t write_mask;
    };
    constexpr Output outputs[] = {{true, true, 15}, {true, false, 15}, {true, true, 8},
                                  {true, true, 7},  {true, true, 0},   {false, true, 0}};
    constexpr uint32_t blends[][2] = {{kBlendOne, kBlendZero}, {0x302, 0x303}, {0x8001, 0x8002}, {1, 0x303},
                                      {1, 1},                  {0, 1},         {0x8001, 1},      {0x302, 1},
                                      {0x306, 0},              {0, 0x300},     {0, 0x303},       {0x306, 0x300},
                                      {0x307, 1}};
    std::vector<StandInKey> keys, any;
    for (const Output& o : outputs) {
        for (const auto& [src, dst] : blends) {
            PsoKey k{};
            k.topo = uint32_t(Topology::Triangles);
            k.has_rt = o.color;
            k.has_ds = o.depth;
            k.rtfmt = uint32_t(kBgra);
            k.wmask = o.write_mask;
            k.blend = 1;
            k.src = src;
            k.dst = dst;
            k.op = kBlendAdd;
            for (bool discards : {false, true}) {
                keys.push_back(MakeStandInKey(k, {.discards = discards}));
                if (o.color && o.write_mask == 15) any.push_back(MakeStandInKey(k, {.discards = discards, .any = true}));
            }
            if (!o.write_mask) break;
        }
    }
    keys.insert(keys.end(), any.begin(), any.end());
    return keys;
}

bool FillStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                 const StandInStreams& streams, StandInConstants& out) {
    out = {};
    if (a.topology == Topology::Points) return false;
    PixelState state = StateOf(s, sh.prog);
    Fit fit = FillPixel(pk, state, out);
    if (fit == Fit::Any) {
        out = {};
        state.known = false;
        fit = FillPixel(pk, state, out);
    }
    return fit != Fit::None && FillVertex(s, a, sh, streams, out);
}

}  // namespace gpu
