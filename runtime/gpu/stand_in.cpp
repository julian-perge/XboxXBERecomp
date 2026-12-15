#include "gpu/stand_in.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <iterator>
#include <optional>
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
    kRegCount = 40,
};

enum BlendValue : uint32_t { kBlendZero = 0, kBlendOne = 1, kBlendAdd = 0x8006 };

enum VertexRead : uint32_t { kReadFloat, kReadFloat2H, kReadUnorm8, kReadBgra8, kReadSnorm16, kReadSint16, kReadPacked };
constexpr uint32_t kReadLanesShift = 4;
constexpr uint32_t kReadWordsShift = 8;
constexpr uint32_t kReadFillRgb = 1 << 12;
constexpr uint32_t kReadFillAlpha = 1 << 13;

constexpr uint32_t kMacMov = 1;
constexpr uint32_t kMacArl = 13;
constexpr uint32_t kMacScreenPosition = 16;
constexpr uint32_t kIluShift = 5;
constexpr uint32_t kClipZ = 1 << 8;
constexpr uint32_t kClipW = 1 << 9;
constexpr uint32_t kOutFromIlu = 1 << 10;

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

enum PixelRegister : uint32_t {
    kPixZero = 0,
    kPixConstant0 = 1,
    kPixDiffuse = 4,
    kPixSpecular = 5,
    kPixDiscarded = 7,
    kPixTexture = 8,
    kPixCurrent = 12,
    kPixTemp = 13,
    kPixSum = 14,
    kPixProduct = 15,
};

constexpr uint32_t kPixelFixed = 1 << 0;
constexpr uint32_t kPixelFinal = 1 << 1;
constexpr uint32_t kPixelTwoSided = 1 << 2;
constexpr uint32_t kPixelAlphaTest = 1 << 3;
constexpr uint32_t kPixelQuad = 1 << 4;
constexpr uint32_t kPixelMuxMsb = 1 << 5;
constexpr uint32_t kPixelStageC0 = 1 << 6;
constexpr uint32_t kPixelStageC1 = 1 << 7;
constexpr uint32_t kPixelTextureAlpha = 1 << 8;
constexpr uint32_t kPixelStagesShift = 12;

constexpr uint32_t kModeClipPlane = 5;
constexpr uint32_t kTexelSampled = 1 << 5;
constexpr uint32_t kTexelCoords = 1 << 6;
constexpr uint32_t kTexelFillRgb = 1 << 7;
constexpr uint32_t kTexelFillAlpha = 1 << 8;
constexpr uint32_t kTexelRect = 1 << 9;
constexpr uint32_t kTexelTarget = 1 << 10;
constexpr uint32_t kTexelWide = 1 << 11;
constexpr uint32_t kTexelCube = 1 << 12;
constexpr uint32_t kTexelKill = 1 << 13;
constexpr uint32_t kTexelShadowShift = 14;
constexpr uint32_t kTexelSourceShift = 16;
constexpr uint32_t kTexelDotShift = 18;
constexpr uint32_t kTexelNextSourceShift = 20;
constexpr uint32_t kTexelNextDotShift = 22;
constexpr uint32_t kTexelPlanesShift = 24;

constexpr uint32_t kOpSelect = 2;
constexpr uint32_t kOpDot3 = 22;
constexpr uint32_t kOpMultiplyAdd = 23;
constexpr uint32_t kOpLerp = 24;
constexpr uint32_t kOpDot3Alpha = 25;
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
cbuffer StandIn : register(b2) {
    uint4 draw;
    uint4 material;
    uint4 coords;
    uint4 inputs[16];
    uint4 pixel;
    uint4 textures;
    uint4 combiners[8];
    uint4 microcode[136];
};
)";

constexpr Number kVertexNumbers[] = {
    {"REG_POSITION", kRegPosition}, {"REG_DIFFUSE", kRegDiffuse}, {"REG_SPECULAR", kRegSpecular}, {"REG_FOG", kRegFog},
    {"REG_POINT_SIZE", kRegPointSize}, {"REG_BACK_DIFFUSE", kRegBackDiffuse}, {"REG_BACK_SPECULAR", kRegBackSpecular},
    {"REG_COORD", kRegCoord}, {"REG_INPUT", kRegInput}, {"REG_COUNT", kRegCount},
    {"READ_FLOAT", kReadFloat}, {"READ_FLOAT2H", kReadFloat2H}, {"READ_UNORM8", kReadUnorm8}, {"READ_BGRA8", kReadBgra8},
    {"READ_SNORM16", kReadSnorm16}, {"READ_SINT16", kReadSint16},
    {"READ_LANES", kReadLanesShift}, {"READ_WORDS", kReadWordsShift}, {"READ_FILL_RGB", kReadFillRgb},
    {"READ_FILL_ALPHA", kReadFillAlpha},
    {"MAC_ARL", kMacArl}, {"MAC_SCREEN_POSITION", kMacScreenPosition}, {"ILU_SHIFT", kIluShift},
    {"CLIP_Z", kClipZ}, {"CLIP_W", kClipW}, {"OUT_FROM_ILU", kOutFromIlu},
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
static precise float4 reg[REG_COUNT];
static int a0 = 0;

float4 Operand(uint k) {
    int at = int(k & 255);
    if (k & OPERAND_RELATIVE) at += a0;
    float4 v;
    if (k & OPERAND_CONSTANT) v = c[clamp(at, 0, 191)];
    else v = reg[k & 255];
    v = float4(v[k >> 14 & 3], v[k >> 12 & 3], v[k >> 10 & 3], v[k >> 8 & 3]);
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

void Write(uint k, float4 v) {
    uint at = k >> WRITE_SHIFT & 63;
    uint mask = k >> WRITE_MASK_SHIFT;
    reg[at] = (uint4(8, 4, 2, 1) & uint4(mask, mask, mask, mask)) != 0 ? v : reg[at];
}
)";

const char* kFixedTransformHlsl = R"(
float ReversedClip(float wz, float w);

float4 Material(uint source, float4 value) {
    if (source != 0) value = reg[REG_INPUT + 2 + source];
    return value;
}

VOut FixedTransform() {
    uint light = draw.z, types = draw.w;
    float4 ip = float4(reg[REG_INPUT].xyz, 1);
    precise float4 cp = mul(ip, wvp);
    float3 vp = mul(ip, wv).xyz;
    float3 vn = mul(float4(reg[REG_INPUT + 2].xyz, 0), wvn).xyz;
    if (light & 8) vn = dot(vn, vn) > 0 ? normalize(vn) : vn;
    float4 oD0 = reg[REG_INPUT + 3], oD1 = reg[REG_INPUT + 4];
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
    float4 oT[4];
    for (uint t = 0; t < 4; t++) {
        uint k = coords[t];
        float4 v = reg[k & 63];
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
            if (k & COORD_PROJECTED) v = float4(tc.xyz, tc[k >> COORD_LAST & 3]);
            else v = float4(tc.xy, k & COORD_THIRD ? tc.z : 0, 1);
        }
        oT[t] = v;
    }
    float4 oT0 = oT[0], oT1 = oT[1], oT2 = oT[2], oT3 = oT[3];
)";

const char* kVertexMainHlsl = R"(
VOut main(uint id : SV_VertexID) {
    uint n;
    for (n = 0; n < REG_INPUT; n++) reg[n] = 0;
    for (n = 0; n < 16; n++) reg[REG_INPUT + n] = ReadInput(inputs[n], id);
    if (draw.x != 0) return FixedTransform();
    reg[REG_DIFFUSE] = reg[REG_BACK_DIFFUSE] = float4(0, 0, 0, 1);
    reg[REG_POINT_SIZE] = 1;
    for (n = 0; n < 4; n++) reg[REG_COORD + n] = float4(0, 0, 0, 1);
    precise float4 clip_zv = 0, clip_zr = 0, clip_wv = 1, clip_wr = 0;
    for (n = 0; n < draw.y; n++) {
        uint4 k = microcode[n];
        uint mac = k.x & 31;
        float4 x = Operand(k.y), y = Operand(k.z), z = Operand(k.w);
        precise float4 mr = Mac(mac, x, y, z);
        precise float4 ir = Ilu(k.x >> ILU_SHIFT & 7, z);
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
        Write(k.y, mr);
        Write(k.z, ir);
        Write(k.w, k.x & OUT_FROM_ILU ? ir : mr);
    }
    precise float4 oPos = reg[REG_POSITION];
    float4 oD0 = reg[REG_DIFFUSE], oD1 = reg[REG_SPECULAR], oB0 = reg[REG_BACK_DIFFUSE], oB1 = reg[REG_BACK_SPECULAR];
    float4 oT0 = reg[REG_COORD], oT1 = reg[REG_COORD + 1], oT2 = reg[REG_COORD + 2], oT3 = reg[REG_COORD + 3];
    float4 oFog = reg[REG_FOG];
)";

constexpr Number kPixelNumbers[] = {
    {"PIXEL_FIXED", kPixelFixed}, {"PIXEL_FINAL", kPixelFinal}, {"PIXEL_TWO_SIDED", kPixelTwoSided},
    {"PIXEL_ALPHA_TEST", kPixelAlphaTest}, {"PIXEL_QUAD", kPixelQuad}, {"PIXEL_MUX_MSB", kPixelMuxMsb},
    {"PIXEL_STAGE_C0", kPixelStageC0}, {"PIXEL_STAGE_C1", kPixelStageC1}, {"PIXEL_TEXTURE_ALPHA", kPixelTextureAlpha},
    {"PIXEL_STAGES", kPixelStagesShift},
    {"TEXEL_SAMPLED", kTexelSampled}, {"TEXEL_COORDS", kTexelCoords}, {"TEXEL_FILL_RGB", kTexelFillRgb},
    {"TEXEL_FILL_ALPHA", kTexelFillAlpha}, {"TEXEL_RECT", kTexelRect}, {"TEXEL_TARGET", kTexelTarget},
    {"TEXEL_WIDE", kTexelWide}, {"TEXEL_CUBE", kTexelCube}, {"TEXEL_KILL", kTexelKill}, {"TEXEL_SHADOW", kTexelShadowShift},
    {"TEXEL_SOURCE", kTexelSourceShift}, {"TEXEL_DOT", kTexelDotShift}, {"TEXEL_NEXT_SOURCE", kTexelNextSourceShift},
    {"TEXEL_NEXT_DOT", kTexelNextDotShift}, {"TEXEL_PLANES", kTexelPlanesShift},
    {"R_C0", kPixConstant0}, {"R_FOG", 3}, {"R_V0", kPixDiffuse}, {"R_V1", kPixSpecular}, {"R_TEXTURE", kPixTexture},
    {"R_CURRENT", kPixCurrent}, {"R_SUM", kPixSum}, {"R_PRODUCT", kPixProduct},
};

const char* kTexelHlsl = R"(
static float4 r[16];
static float4 coord[4];
static float product[4];

float2 TexUv(uint i, uint k, float2 uv) {
    if (k & TEXEL_RECT) uv = uv / texsize[i].xy;
    uv = uv + texsize[i].zw;
    if (k & TEXEL_TARGET) {
        uv = uv * float2(1 - rtsides[i], 1) + float2(rtsides[i] * 0.5, 0);
        uv = uv + rtshift[i] * (ddx(uv) + ddy(uv));
    }
    return uv;
}

float3 DotInput(uint map, float3 u) {
    if (map == 1) u = sbyte(u, 128, 128, 127);
    else if (map == 2) u = sbyte(u, -0.5, 255.5, 127.5);
    else if (map == 3) u = sbyte(u, 0, 256, 127);
    return u;
}

float3 Coordinates(uint i, uint k, float4 source) {
    float4 q = coord[i];
    float z = k & TEXEL_CUBE ? 1 : 0;
    float3 at = q.xyz;
    switch (k & 31) {
        case 1: at = float3(q.xy / q.w, z); break;
        case 2: at = q.xyz / q.w; break;
        case 6: case 7: {
            float2 duv = sbyte(source.bgr, 0, 256, 127).xy;
            at = float3(q.xy + float2(dot(bumpmat[i].xz, duv), dot(bumpmat[i].yw, duv)), z);
            break;
        }
        case 9: at = float3(product[i - 1], product[i], z); break;
        case 0xB: {
            float3 next = DotInput(k >> TEXEL_NEXT_DOT & 3, r[R_TEXTURE + (k >> TEXEL_NEXT_SOURCE & 3)].rgb);
            at = float3(product[i - 1], product[i], dot(coord[i + 1].xyz, next));
            break;
        }
        case 0xC: {
            float3 nrm = float3(product[i - 2], product[i - 1], product[i]);
            float3 eye = float3(coord[i - 2].w, coord[i - 1].w, coord[i].w);
            at = 2 * nrm * dot(nrm, eye) / dot(nrm, nrm) - eye;
            break;
        }
        case 0xD: case 0xE: at = float3(product[i - 2], product[i - 1], product[i]); break;
        case 0xF: at = float3(source.ar, z); break;
        case 0x10: at = float3(source.gb, z); break;
    }
    return at;
}
)";

const char* kCombinerHlsl = R"(
static const float4 kInputMap[8] = {
    float4(0, 1e30, 1, 0), float4(0, 1, -1, 1), float4(0, 1e30, 2, -1), float4(0, 1e30, -2, 1),
    float4(0, 1e30, 1, -0.5), float4(0, 1e30, -1, 0.5), float4(-1e30, 1e30, 1, 0), float4(-1e30, 1e30, -1, 0)};
static const float2 kOutputMap[8] = {float2(0, 1), float2(0.5, 1), float2(0, 2), float2(0.5, 2),
                                     float2(0, 4), float2(0, 1), float2(0, 0.5), float2(0, 1)};

float4 Input(uint rgb, uint alpha) {
    float4 x = r[rgb & 15], y = r[alpha & 15];
    float4 v = float4(rgb & 16 ? x.aaa : x.rgb, alpha & 16 ? y.a : y.b);
    float4 m = kInputMap[rgb >> 5 & 7], n = kInputMap[alpha >> 5 & 7];
    return clamp(v, float4(m.xxx, n.x), float4(m.yyy, n.y)) * float4(m.zzz, n.z) + float4(m.www, n.w);
}

void Combine(uint4 k) {
    float4 a = Input(k.x >> 24, k.y >> 24), b = Input(k.x >> 16, k.y >> 16);
    float4 c = Input(k.x >> 8, k.y >> 8), d = Input(k.x, k.y);
    float4 ab = a * b, cd = c * d;
    if (k.z & 0x2000) ab.rgb = dot(a.rgb, b.rgb);
    if (k.z & 0x1000) cd.rgb = dot(c.rgb, d.rgb);
    float r0a = r[R_CURRENT].a;
    bool second = pixel.x & PIXEL_MUX_MSB ? r0a >= 0.5 : (uint(r0a * 255) & 1) == 1;
    float4 sum = ab + cd, picked = second ? cd : ab;
    if (k.z & 0x4000) sum.rgb = picked.rgb;
    if (k.w & 0x4000) sum.a = picked.a;
    float2 m = kOutputMap[k.z >> 15 & 7], n = kOutputMap[k.w >> 15 & 7];
    float4 bias = float4(m.xxx, n.x), scale = float4(m.yyy, n.y);
    ab = clamp((ab - bias) * scale, -1, 1);
    cd = clamp((cd - bias) * scale, -1, 1);
    sum = clamp((sum - bias) * scale, -1, 1);
    r[k.z >> 4 & 15].rgb = ab.rgb;
    if (k.z & 0x80000) r[k.z >> 4 & 15].a = ab.b;
    r[k.z & 15].rgb = cd.rgb;
    if (k.z & 0x40000) r[k.z & 15].a = cd.b;
    r[k.z >> 8 & 15].rgb = sum.rgb;
    r[k.w >> 4 & 15].a = ab.a;
    r[k.w & 15].a = cd.a;
    r[k.w >> 8 & 15].a = sum.a;
}

float4 FinalCombine(uint abcd, uint efg) {
    float3 v1 = r[R_V1].rgb, r0 = r[R_CURRENT].rgb;
    if (efg & 0x40) v1 = 1 - v1;
    if (efg & 0x20) r0 = 1 - r0;
    float3 sum = v1 + r0;
    if (efg & 0x80) sum = saturate(sum);
    r[R_SUM] = float4(sum, 0);
    r[R_PRODUCT] = float4(Input(efg >> 24, 0).rgb * Input(efg >> 16, 0).rgb, 0);
    float3 a = Input(abcd >> 24, 0).rgb, b = Input(abcd >> 16, 0).rgb, c = Input(abcd >> 8, 0).rgb;
    float4 d = Input(abcd, efg >> 8);
    return float4(d.rgb + lerp(c, b, a), d.a);
}

float4 Argument(uint k) {
    float4 v = r[k & 15];
    if (k & 0x20) v = v.aaaa;
    if (k & 0x10) v = 1 - v;
    return v;
}

float4 StageOp(uint k) {
    float4 a1 = Argument(k >> 8), a2 = Argument(k >> 16), a0 = Argument(k >> 24);
    float4 v = a1;
    switch (k & 31) {
        case 4: v = a1 * a2; break;
        case 5: v = a1 * a2 * 2; break;
        case 6: v = a1 * a2 * 4; break;
        case 7: v = a1 + a2; break;
        case 8: v = a1 + a2 - 0.5; break;
        case 9: v = (a1 + a2 - 0.5) * 2; break;
        case 10: v = a1 - a2; break;
        case 11: v = a1 + a2 * (1 - a1); break;
        case 20: v = a1 + a2 * (1 - a1.a); break;
        case 21: v = (1 - a1) * a2 + a1.a; break;
        case 22: v = dot((a1.rgb - 0.5) * 2, (a2.rgb - 0.5) * 2); break;
        case 23: v = a0 + a1 * a2; break;
        case 24: v = lerp(a2, a1, a0); break;
        case 25: v = dot((float3(a1.a, 0, 0) - 0.5) * 2, (float3(a2.a, 0, 0) - 0.5) * 2); break;
    }
    return saturate(v);
}
)";

const char* kPixelMainHlsl = R"(
float4 main(VOut i, bool front : SV_IsFrontFace) : SV_Target {
    if (!(pixel.x & PIXEL_QUAD)) i.e = 0;
    coord[0] = i.tc0;
    coord[1] = i.tc1;
    coord[2] = i.tc2;
    coord[3] = i.tc3;
    uint n;
    for (n = 0; n < 16; n++) r[n] = 0;
    bool back = (pixel.x & PIXEL_TWO_SIDED) && !front;
    r[R_V0] = back ? i.b0 : i.d0;
    r[R_V1] = back ? i.b1 : i.d1;
    if (misc.w == 0) r[R_V1] = float4(0, 0, 0, 1);
    r[R_FOG] = float4(fogcolor.rgb, saturate(i.fogamt));
    bool kill = false;
    for (n = 0; n < 4; n++) {
        uint k = textures[n];
        float4 source = r[R_TEXTURE + (k >> TEXEL_SOURCE & 3)];
        product[n] = dot(coord[n].xyz, DotInput(k >> TEXEL_DOT & 3, source.rgb));
        float rgb = k & TEXEL_FILL_RGB ? 1 : 0;
        float4 texel = float4(rgb, rgb, rgb, k & TEXEL_FILL_ALPHA ? 1 : 0);
        if (k & TEXEL_SAMPLED) texel = Texel(n, k, Coordinates(n, k, source), i.pos.xy);
        else if (k & TEXEL_COORDS) texel = coord[n];
        if ((k & 31) == 7) texel *= bumplum[n].x * source.r + bumplum[n].y;
        uint planes = k >> TEXEL_PLANES;
        bool4 kept_below = (uint4(1, 2, 4, 8) & uint4(planes, planes, planes, planes)) != 0;
        if ((k & 31) == 5 && any((coord[n] < 0) != kept_below)) kill = true;
        if ((k & TEXEL_KILL) && texel.a == 0) kill = true;
        r[R_TEXTURE + n] = texel;
    }
    if (DISCARDS && kill) discard;
    uint stages = pixel.x >> PIXEL_STAGES;
    if (pixel.x & PIXEL_FIXED) {
        r[R_C0] = tfactor;
        r[R_CURRENT] = r[R_V0];
        for (n = 0; n < stages; n++) r[combiners[n].z] = float4(StageOp(combiners[n].x).rgb, StageOp(combiners[n].y).a);
        r[R_CURRENT].rgb += r[R_V1].rgb;
    } else {
        r[R_CURRENT].a = pixel.x & PIXEL_TEXTURE_ALPHA ? r[R_TEXTURE].a : 1;
        for (n = 0; n < stages; n++) {
            r[R_C0] = pc[pixel.x & PIXEL_STAGE_C0 ? n * 2 : 0];
            r[R_C0 + 1] = pc[pixel.x & PIXEL_STAGE_C1 ? n * 2 + 1 : 1];
            r[R_SUM] = float4(r[R_V1].rgb + r[R_CURRENT].rgb, 0);
            Combine(combiners[n]);
        }
    }
    float4 outc;
    if (pixel.x & PIXEL_FINAL) {
        r[R_C0] = pc[16];
        r[R_C0 + 1] = pc[17];
        outc = FinalCombine(pixel.y, pixel.z);
    } else {
        outc = float4(lerp(r[R_FOG].rgb, saturate(r[R_CURRENT].rgb), r[R_FOG].a), saturate(r[R_CURRENT].a));
    }
    if (DISCARDS && (pixel.x & PIXEL_ALPHA_TEST)) alphatest(outc.a);
    outc.rgb = saturate(outc.rgb);
    return outc;
}
)";

std::string TexelHlsl(const std::array<StageKind, 4>& kinds) {
    constexpr const char* kTypes[] = {"Texture2D", "Texture3D", "TextureCube", "Texture2D<float>"};
    constexpr const char* kTaps[] = {
        "{\n            at.xy = TexUv(%d, k, at.xy);\n"
        "            if (k & TEXEL_WIDE) v = spreadtap(tex%d, smp%d, at.xy, spread[%d], 1);\n"
        "            else v = tex%d.Sample(smp%d, at.xy);\n            break;\n        }\n",
        "v = tex%d.Sample(smp%d, at); break;\n",
        "v = tex%d.Sample(smp%d, at); break;\n",
        "v = shadow(tex%d, smp%d, TexUv(%d, k, at.xy), at.z, int(k >> TEXEL_SHADOW & 3), px, texsize[%d].xy); break;\n",
    };
    std::string declared;
    std::string taps;
    for (int i = 0; i < 4; i++) {
        size_t kind = size_t(kinds[size_t(i)]);
        const char* sampler = kinds[size_t(i)] == StageKind::Shadow ? "SamplerComparisonState" : "SamplerState";
        char line[512];
        snprintf(line, sizeof(line), "%s tex%d : register(t%d);\n%s smp%d : register(s%d);\n", kTypes[kind], i, i, sampler,
                 i, i);
        declared += line;
        snprintf(line, sizeof(line), kTaps[kind], i, i, i, i, i, i);
        taps += "        case " + std::to_string(i) + ": " + line;
    }
    return declared + "\nfloat4 Texel(uint i, uint k, float3 at, float2 px) {\n    float4 v = 0;\n    switch (i) {\n" + taps +
           "    }\n    return v;\n}\n";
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

void DecodeInstruction(const uint32_t* k, uint32_t clip, uint32_t (&out)[4]) {
    uint32_t mac = Field(k, 1, 21, 4), ilu = Field(k, 1, 25, 3);
    uint32_t swizzle = Field(k, 2, 2, 8);
    bool scalar = ilu >= 2 && ilu <= 6;
    if (scalar) swizzle = (swizzle >> 6) * 0x55;
    out[0] = mac | ilu << kIluShift | clip;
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
    uint32_t& count = out.vertex[1];
    for (uint32_t n = 0; n * 4 + 4 <= program.size(); n++) {
        const uint32_t* k = &program[n * 4];
        bool runs = Field(k, 1, 21, 4) || Field(k, 1, 25, 3);
        uint32_t clip = rows && rows->z == n ? kClipZ : rows && rows->w == n ? kClipW : 0;
        if (runs && count == std::size(out.program)) return false;
        if (runs) DecodeInstruction(k, clip, out.program[count++]);
        if (Field(k, 3, 0, 1)) break;
    }
    return true;
}

uint32_t CoordRegister(uint32_t key) { return kRegInput + 9 + (key & 3); }

void PretransformedProgram(const FixedKey& f, StandInConstants& out) {
    auto move = [&](uint32_t mac, uint32_t from, uint32_t to) {
        uint32_t* k = out.program[out.vertex[1]++];
        k[0] = mac;
        k[1] = ReadFrom(from) | WriteTo(to, 0xF);
        k[2] = k[3] = ReadFrom(kRegDiscarded);
    };
    move(kMacScreenPosition, kRegInput, kRegPosition);
    move(kMacMov, kRegInput + 3, kRegDiffuse);
    move(kMacMov, kRegInput + 4, kRegSpecular);
    move(kMacMov, kRegInput + 5, kRegFog);
    move(kMacMov, kRegInput + 3, kRegBackDiffuse);
    move(kMacMov, kRegInput + 4, kRegBackSpecular);
    for (uint32_t t = 0; t < 4; t++) move(kMacMov, CoordRegister(f.tex[t]), kRegCoord + t);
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
    uint32_t k = CoordRegister(key) | source << kCoordSourceShift;
    if (!count) return k;
    k |= kCoordTransform | (std::min<uint32_t>(count, 4) - 1) << kCoordLastShift;
    return k | (key & 0x800 ? kCoordProjected : 0) | (count >= 3 ? kCoordThird : 0);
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
    if (t.mode == 4) k |= kTexelCoords;
    if (t.mode == 0) k |= kTexelFillAlpha;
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
        out.textures[i] = TextureWord(t, pk.tex[i]) | (KillsByAlpha(pk, i) ? kTexelKill : 0) |
                          ((pk.compare_mode >> (i * 4)) & 0xF) << kTexelPlanesShift;
    }
    return true;
}

uint32_t CombinerInputs(uint32_t inputs) {
    for (int shift = 0; shift < 32; shift += 8) {
        uint32_t reg = (inputs >> shift) & 0xF;
        if (reg == 6 || reg == 7) inputs &= ~(0xFu << shift);
    }
    return inputs;
}

uint32_t CombinerOutputs(uint32_t outputs) {
    for (int shift = 0; shift < 12; shift += 4) {
        uint32_t reg = (outputs >> shift) & 0xF;
        bool written = reg == 4 || reg == 5 || (reg >= 8 && reg <= 13);
        if (!written) outputs = (outputs & ~(0xFu << shift)) | kPixDiscarded << shift;
    }
    return outputs;
}

bool FillCombiners(const PixelKey& pk, StandInConstants& out) {
    uint32_t stages = std::min<uint32_t>(pk.count & 0xFF, 8);
    uint32_t& flags = out.pixel[0];
    flags |= stages << kPixelStagesShift;
    if ((pk.count >> 8) & 1) flags |= kPixelMuxMsb;
    if ((pk.count >> 12) & 1) flags |= kPixelStageC0;
    if ((pk.count >> 16) & 1) flags |= kPixelStageC1;
    if (pk.tex_modes & 0x1F) flags |= kPixelTextureAlpha;
    if (pk.final_abcd || pk.final_efg) flags |= kPixelFinal;
    out.pixel[1] = CombinerInputs(pk.final_abcd);
    out.pixel[2] = CombinerInputs(pk.final_efg & ~0xFFu) | (pk.final_efg & 0xFF);
    for (uint32_t i = 0; i < stages; i++) {
        uint32_t(&k)[4] = out.combiners[i];
        k[0] = CombinerInputs(pk.rgb_in[i]);
        k[1] = CombinerInputs(pk.a_in[i]);
        k[2] = CombinerOutputs(pk.rgb_out[i]);
        k[3] = CombinerOutputs(pk.a_out[i]);
    }
    return FillCombinerTextures(pk, out);
}

uint32_t StageArgument(uint32_t a, uint32_t stage) {
    const uint32_t regs[] = {kPixDiffuse, kPixCurrent, kPixTexture + stage, kPixConstant0, kPixSpecular, kPixTemp};
    uint32_t source = a & 0xF;
    return (source < std::size(regs) ? regs[source] : uint32_t(kPixCurrent)) | (a & (kArgComplement | kArgAlpha));
}

uint32_t StageWord(uint32_t op, uint32_t a1, uint32_t a2 = kPixZero, uint32_t a0 = kPixZero) {
    return op | a1 << 8 | a2 << 16 | a0 << 24;
}

uint32_t FixedStageOp(const uint32_t* f, uint32_t stage, bool alpha) {
    uint32_t op = f[0];
    uint32_t a1 = StageArgument(f[1], stage), a2 = StageArgument(f[2], stage), a0 = StageArgument(f[3], stage);
    uint32_t texture_alpha = (kPixTexture + stage) | kArgAlpha;
    if (alpha && op >= 18 && op <= 21) return StageWord(kOpSelect, a1);
    switch (op) {
        case 2: case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 20: case 21:
            return StageWord(op, a1, a2);
        case 3: return StageWord(kOpSelect, a2);
        case 12: return StageWord(kOpLerp, a1, a2, kPixDiffuse | kArgAlpha);
        case 13: return StageWord(kOpLerp, a1, a2, kPixCurrent | kArgAlpha);
        case 14: return StageWord(kOpLerp, a1, a2, texture_alpha);
        case 15: return StageWord(kOpLerp, a1, a2, kPixConstant0 | kArgAlpha);
        case 16: return StageWord(kOpMultiplyAdd, a2, texture_alpha | kArgComplement, a1);
        case 18: return StageWord(kOpMultiplyAdd, a2, a1 | kArgAlpha, a1);
        case 19: return StageWord(kOpMultiplyAdd, a1, a2, a1 | kArgAlpha);
        case 22: return StageWord(alpha ? kOpDot3Alpha : kOpDot3, a1, a2);
        case 23: return StageWord(kOpMultiplyAdd, a1, a2, a0);
        case 24: return StageWord(kOpLerp, a1, a2, a0);
        default: return StageWord(kOpSelect, kPixCurrent);
    }
}

uint32_t FixedTextureWord(const PixelKey& pk, uint32_t stage) {
    const TexInfo& info = pk.tex[stage];
    if (info.kind == kTexNone) return kTexelFillRgb | kTexelFillAlpha;
    uint32_t mode = info.shadow ? 2 : info.kind == kTex2D && (pk.proj >> stage) & 1 ? 1 : 3;
    return TextureWord({mode}, info) | (KillsByAlpha(pk, stage) ? kTexelKill : 0);
}

void FillFixedStages(const PixelKey& pk, StandInConstants& out) {
    uint32_t stages = FixedStages(pk);
    for (uint32_t i = 0; i < stages; i++) {
        const uint32_t* f = pk.ff[i];
        uint32_t(&k)[4] = out.combiners[i];
        out.textures[i] = FixedTextureWord(pk, i);
        k[0] = FixedStageOp(f, i, false);
        k[1] = FixedStageOp(f + 4, i, true);
        k[2] = f[8] == 5 ? kPixTemp : kPixCurrent;
    }
    out.pixel[0] |= kPixelFixed | stages << kPixelStagesShift;
}

bool FillPixel(const PixelKey& pk, StandInConstants& out) {
    if (pk.two_sided) out.pixel[0] |= kPixelTwoSided;
    if (pk.alphatest) out.pixel[0] |= kPixelAlphaTest;
    if (pk.quad) out.pixel[0] |= kPixelQuad;
    if (pk.programmable) return FillCombiners(pk, out);
    FillFixedStages(pk, out);
    return true;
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
    return QuadHlsl(Defines(kPixelNumbers, std::size(kPixelNumbers)) + discards + parts.common + kConstantsHlsl +
                    parts.pixel_helpers + kTexelHlsl + TexelHlsl(key.kinds) + kCombinerHlsl + kPixelMainHlsl);
}

StandInPixelKey MakeStandInPixelKey(const PixelKey& pk) {
    StandInPixelKey key;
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
    std::vector<StandInKey> keys;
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
            for (bool discards : {false, true}) keys.push_back(MakeStandInKey(k, {.discards = discards}));
            if (!o.write_mask) break;
        }
    }
    return keys;
}

bool FillStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                 const StandInStreams& streams, StandInConstants& out) {
    out = {};
    if (a.topology == Topology::Points) return false;
    return FillVertex(s, a, sh, streams, out) && FillPixel(pk, out);
}

}  // namespace gpu
