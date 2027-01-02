#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

#include "gpu.h"
#include "gpu/spirv.h"
#include "gpu/stand_in.h"
#include "kernel/kernel.h"
extern "C" {
#include "nv2a_vsh_interp.h"
}

using namespace gpu;

namespace {

Gpu g;
std::mt19937 rng;
int failures = 0;
int show = 3;

uint32_t Below(uint32_t n) { return rng() % n; }
bool Chance(float p) { return float(rng() % 10000) < p * 10000; }
float Uniform(float lo, float hi) { return lo + (hi - lo) * float(rng() >> 8) / float(1 << 24); }
uint32_t ToBits(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}

void Save(const std::string& name, const std::string& hlsl) {
    std::string file = name + ".hlsl";
    std::replace(file.begin(), file.end(), ' ', '_');
    std::ofstream(file) << hlsl;
}

std::atomic<int> compile_errors{0};
VkShaderModule CompileModule(const std::string& src, const char* profile) {
    std::string errors;
    auto code = CompileSpirv(src, "main", profile, errors);
    if (!code) {
        fprintf(stderr, "%s compile failed: %s\n", profile, errors.substr(0, 1500).c_str());
        Save("compile_error_" + std::to_string(compile_errors++), src);
        return VK_NULL_HANDLE;
    }
    return g.Module(code->GetBufferPointer(), code->GetBufferSize());
}

void Parallel(size_t n, const std::function<void(size_t)>& f) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> t;
    for (unsigned i = 0; i < std::min<unsigned>(10, std::thread::hardware_concurrency()); i++)
        t.emplace_back([&] {
            for (size_t k; (k = next++) < n;) f(k);
        });
    for (auto& x : t) x.join();
}

// ---------------------------------------------------------------- vertex scenes

struct Op {
    uint32_t mux = 1, reg = 0, swizzle = 0x1B, negate = 0;
};
Op Temp(uint32_t r, uint32_t sw = 0x1B, uint32_t neg = 0) { return {1, r, sw, neg}; }
Op In(uint32_t sw = 0x1B, uint32_t neg = 0) { return {2, 0, sw, neg}; }
Op Const(uint32_t sw = 0x1B, uint32_t neg = 0) { return {3, 0, sw, neg}; }
struct Ins {
    uint32_t mac = 0, ilu = 0, constant = 0, input = 0;
    Op a, b, c;
    uint32_t mac_mask = 0, temp = 0, ilu_mask = 0, out_mask = 0, out = 0, out_ilu = 0, relative = 0, last = 0;
};
void Emit(std::vector<uint32_t>& p, const Ins& i) {
    uint32_t w1 = i.ilu << 25 | i.mac << 21 | i.constant << 13 | i.input << 9 | i.a.negate << 8 | i.a.swizzle;
    uint32_t w2 = i.a.reg << 28 | i.a.mux << 26 | i.b.negate << 25 | i.b.swizzle << 17 | i.b.reg << 13 | i.b.mux << 11 |
                  i.c.negate << 10 | i.c.swizzle << 2 | i.c.reg >> 2;
    uint32_t w3 = (i.c.reg & 3) << 30 | i.c.mux << 28 | i.mac_mask << 24 | i.temp << 20 | i.ilu_mask << 16 | i.out_mask << 12 |
                  1 << 11 | i.out << 3 | i.out_ilu << 2 | i.relative << 1 | i.last;
    p.insert(p.end(), {0, w1, w2, w3});
}

struct Scene {
    State s;
    Assembled a;
    DrawShaders sh;
    DrawConstants dc{};
    std::string label;
    std::vector<float> tc0_x;  // what both shaders must give for each vertex, empty when only their difference counts
};
using ScenePtr = std::unique_ptr<Scene>;

uint32_t guest_used = 0x1000;
uint32_t GuestTake(uint32_t bytes) {
    uint32_t at = (guest_used + 63) & ~63u;
    guest_used = at + bytes;
    if (guest_used > (64u << 20)) {
        fprintf(stderr, "guest memory is full\n");
        exit(2);
    }
    return at;
}
uint8_t* AddStream(State& s, int stream, uint32_t stride, uint32_t vertices) {
    uint32_t vb = GuestTake(16), data = GuestTake(stride * vertices + 16);
    kernel::W32(vb + 4, data);
    s.streams[size_t(stream)] = {vb, stride};
    return kernel::g_base + data;
}

void RandomBytes(uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) p[i] = uint8_t(rng());
}

uint32_t TypeSize(uint32_t t) {
    if (t == 0x72) return 12;
    uint32_t n = t >> 4;
    switch (t & 15) {
        case 0: case 6: return 4;
        case 1: case 5: return 2 * n;
        case 4: return n;
        default: return 4 * n;
    }
}
void RandomElement(uint32_t type, uint8_t* p, float lo = -1, float hi = 1) {
    uint32_t kind = type & 15;
    if (kind == 2) {
        for (uint32_t i = 0; i < TypeSize(type) / 4; i++) {
            float f = float(int(Below(129)) - 64) / 64 * (hi - lo) / 2 + (hi + lo) / 2;
            if (Chance(0.3f)) f = Uniform(lo, hi);
            std::memcpy(p + i * 4, &f, 4);
        }
    } else {
        RandomBytes(p, TypeSize(type));
    }
}

constexpr uint32_t kTypes[] = {0x12, 0x22, 0x32, 0x42, 0x72, 0x40, 0x11, 0x21, 0x31, 0x41, 0x14, 0x24, 0x34, 0x44,
                               0x15, 0x25, 0x35, 0x45, 0x16};

// one or two streams with the registers of regs in them
void Declare(Scene& sc, uint32_t regs, const std::function<uint32_t(uint32_t)>& type, uint32_t vertices,
             const std::function<void(uint32_t, uint32_t, uint8_t*)>& fill) {
    State& s = sc.s;
    auto vs = std::make_shared<VertexShader>();
    if (s.vs) *vs = *s.vs;
    uint32_t stride[2] = {};
    for (uint32_t r = 0; r < 16; r++) {
        if (!(regs >> r & 1)) continue;
        uint32_t t = type(r), k = r && Chance(0.3f);
        uint32_t size = TypeSize(t), align = std::min(4u, size);
        if (align == 3) align = 4;
        stride[k] = (stride[k] + align - 1) / align * align;
        vs->inputs[r] = {int(k), stride[k], t};
        stride[k] += size;
    }
    uint8_t* data[2] = {};
    for (int k = 0; k < 2; k++) {
        stride[k] = (stride[k] + 3) & ~3u;
        if (stride[k]) data[k] = AddStream(s, k, stride[k], vertices);
    }
    for (uint32_t r = 0; r < 16; r++) {
        if (!(regs >> r & 1)) continue;
        const auto& in = vs->inputs[r];
        for (uint32_t v = 0; v < vertices; v++) fill(r, v, data[in.stream] + v * stride[in.stream] + in.offset);
    }
    s.vs = vs;
    s.vs_handle = 0x1001;
}

void Classify(Scene& sc, uint32_t count) {
    if (!Assemble(sc.s, 5, 0, count, nullptr, sc.a)) {
        fprintf(stderr, "Assemble refused a scene\n");
        exit(2);
    }
    sc.sh = ClassifyShaders(sc.s, sc.a, count);
}

void Constants(Scene& sc, uint32_t pad = 0) {
    GuestExtent size{640, 480, pad};
    FillSurfaceConstants(sc.s, size, sc.sh.prog, sc.dc);
    FillFogConstants(sc.s, sc.sh.prog, sc.dc);
    if (sc.sh.fixed_transform) {
        FillTransformConstants(sc.s, size, sc.dc);
        FillLightConstants(sc.s, sc.sh.fk, sc.dc);
    }
    if (Chance(0.2f)) {
        sc.dc.zparams[0] = 0.01f;
        sc.dc.zparams[1] = 100;
        sc.dc.zparams[2] = Chance(0.5f) ? 0.001f : 0;
    } else if (Chance(0.3f)) {
        sc.dc.zparams[2] = 3.0f / 16777215;
    }
}

void RandomFog(State& s) {
    s.rs[kRsFogEnable] = Chance(0.7f);
    s.rs[kRsFogTableMode] = Below(4);
    s.rs[kRsFogStart] = ToBits(Uniform(0, 5));
    s.rs[kRsFogEnd] = ToBits(Uniform(6, 60));
    s.rs[kRsFogDensity] = ToBits(Uniform(0, 0.2f));
}

constexpr uint32_t kInputRegs[] = {0, 1, 2, 3, 4, 9, 10, 11, 12};
constexpr uint32_t kFuzzVertices = 24;

Op FuzzOperand(const std::vector<uint32_t>& written, bool constant_only) {
    uint32_t mux = written.empty() ? 2 + Below(2) : std::array<uint32_t, 4>{1, 1, 2, 3}[Below(4)];
    if (constant_only) mux = 3;
    uint32_t reg = mux == 1 ? written[Below(uint32_t(written.size()))] : 0;
    return {mux, reg, Chance(0.6f) ? 0x1Bu : Below(256), Chance(0.2f)};
}

// vertex_state of tools/blood/core/shader/fuzz.blood; wild: every format, a0, oB0 and oB1, missing inputs
ScenePtr FuzzProgram(bool wild, bool written_first = false) {
    auto sc = std::make_unique<Scene>();
    uint32_t regs = 1;
    for (uint32_t r : kInputRegs)
        if (Chance(wild ? 0.5f : 0.6f) || written_first) regs |= 1u << r;
    for (auto& c : sc->s.vsc)
        for (float& v : c) v = (Chance(0.5f) ? -1.0f : 1.0f) * float(1 + Below(16)) / 8;
    uint32_t one = 16 + Below(160);
    sc->s.vsc[one] = {1, 1, 1, 1};
    auto vs = std::make_shared<VertexShader>();
    std::vector<uint32_t> written;
    auto wrote = [&](uint32_t r) {
        if (std::find(written.begin(), written.end(), r) == written.end()) written.push_back(r);
    };
    for (uint32_t r = 0; written_first && r < 13; r++) {
        Ins i;
        i.mac = 1, i.constant = 16 + Below(160), i.a = Const(), i.temp = r, i.mac_mask = 0xF;
        Emit(vs->program, i);
        wrote(r);
    }
    uint32_t length = 3 + Below(wild ? 30 : 11);
    for (uint32_t n = 0; n < length; n++) {
        Ins i;
        i.mac = Chance(0.8f) ? 1 + Below(13) : 0;
        i.ilu = !i.mac || Chance(wild ? 0.4f : 0.15f) ? 1 + Below(7) : 0;
        do i.temp = Below(wild ? 13 : 12);
        while (i.mac && i.ilu && i.temp == 1);
        bool to_output = Chance(0.35f) && i.mac != 13;
        i.constant = 16 + Below(160);
        i.input = kInputRegs[Below(9)];
        i.a = FuzzOperand(written, false);
        i.b = FuzzOperand(written, false);
        i.c = FuzzOperand(written, i.ilu && !wild);
        i.relative = wild && Chance(0.3f);
        if (i.mac && i.mac != 13 && (!to_output || wild)) {
            i.mac_mask = 1 + Below(15);
            wrote(i.temp);
        }
        if (i.ilu && (!i.mac || Chance(0.5f))) {
            i.ilu_mask = 1 + Below(15);
            wrote(i.mac ? 1 : i.temp);
        }
        if (to_output) {
            constexpr uint32_t outs[] = {0, 3, 4, 5, 9, 10, 11, 12, 7, 8, 6};
            i.out = outs[Below(wild ? 11 : 8)];
            i.out_mask = i.out == 5 && !wild ? 8 : 1 + Below(15);
            i.out_ilu = i.ilu && (!i.mac || Chance(0.5f));
        }
        Emit(vs->program, i);
    }
    Ins last;
    last.mac = 1;
    last.a = written.empty() ? In() : Temp(written[Below(uint32_t(written.size()))]);
    last.out_mask = 0xE;
    Emit(vs->program, last);
    Ins w;
    w.mac = 1;
    w.constant = one;
    w.a = Const();
    w.out_mask = 1;
    w.last = 1;
    Emit(vs->program, w);
    Emit(vs->program, w);  // never runs
    sc->s.vs = vs;
    Declare(*sc, regs, [&](uint32_t) { return wild ? kTypes[Below(std::size(kTypes))] : 0x42u; }, kFuzzVertices,
            [](uint32_t, uint32_t, uint8_t* p) { RandomElement(0x42, p); });
    if (wild) {
        // Declare wrote float4 values: give each element bytes of its own type
        const auto& in = sc->s.vs->inputs;
        for (uint32_t r = 0; r < 16; r++) {
            if (!(regs >> r & 1)) continue;
            const auto& st = sc->s.streams[size_t(in[r].stream)];
            uint8_t* data = kernel::g_base + kernel::R32(st.vb + 4) + in[r].offset;
            for (uint32_t v = 0; v < kFuzzVertices; v++) RandomElement(in[r].type, data + v * st.stride);
        }
    }
    RandomFog(sc->s);
    Classify(*sc, kFuzzVertices);
    sc->sh.quad = Chance(0.3f);
    Constants(*sc, Chance(0.3f) ? 107 : 0);
    return sc;
}

using Mat = std::array<float, 16>;
Mat Mul(const Mat& x, const Mat& y) {
    Mat o{};
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            for (int k = 0; k < 4; k++) o[size_t(r * 4 + c)] += x[size_t(r * 4 + k)] * y[size_t(k * 4 + c)];
    return o;
}
Mat Rotation() {
    float a = Uniform(0, 6.28f), b = Uniform(0, 6.28f);
    Mat x{std::cos(a), std::sin(a), 0, 0, -std::sin(a), std::cos(a), 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Mat y{1, 0, 0, 0, 0, std::cos(b), std::sin(b), 0, 0, -std::sin(b), std::cos(b), 0, 0, 0, 0, 1};
    return Mul(x, y);
}
Mat World() {
    Mat m = Rotation();
    float k = Uniform(0.5f, 2);
    for (int i = 0; i < 12; i++) m[size_t(i)] *= k;
    m[12] = Uniform(-1, 1), m[13] = Uniform(-1, 1), m[14] = Uniform(-1, 1);
    return m;
}
Mat View() {
    Mat m = Rotation();
    m[12] = Uniform(-1, 1), m[13] = Uniform(-1, 1), m[14] = Uniform(4, 12);
    return m;
}
Mat Projection() {
    float n = Uniform(0.1f, 1), f = Uniform(50, 2000), y = Uniform(1, 2.5f);
    return {y * 0.75f, 0, 0, 0, 0, y, 0, 0, 0, 0, f / (f - n), 1, 0, 0, -n * f / (f - n), 0};
}

// the code the XDK's shader builder ends every program with: clip space to the console's screen
void XdkEnd(std::vector<uint32_t>& p) {
    Ins a;
    a.mac = 2, a.ilu = 3, a.constant = 58;
    a.a = Temp(12), a.b = Const(), a.c = Temp(12, 0xFF);
    a.out_mask = 0xE, a.ilu_mask = 8, a.temp = 1;
    Emit(p, a);
    Ins b;
    b.mac = 4, b.constant = 59;
    b.a = Temp(12), b.b = Temp(1, 0), b.c = Const();
    b.out_mask = 0xE, b.last = 1;
    Emit(p, b);
}

// programs as the XDK's assembler writes them, over a perspective camera
ScenePtr TransformProgram(uint32_t form, uint32_t vertices = 96) {
    auto sc = std::make_unique<Scene>();
    auto& c = sc->s.vsc;
    for (auto& v : c)
        for (float& x : v) x = Uniform(-1, 1);
    Mat m = Mul(Mul(World(), View()), Projection());
    for (size_t r = 0; r < 4; r++)
        for (size_t k = 0; k < 4; k++) c[96 + r][k] = m[k * 4 + r], c[100 + r][k] = m[r * 4 + k];
    for (size_t b = 0; b < 8; b++) {
        Mat w = World();
        for (size_t r = 0; r < 3; r++)
            for (size_t k = 0; k < 4; k++) c[120 + b * 3 + r][k] = w[k * 4 + r];
    }
    c[58] = {320, -240, 16777215, 0};
    c[59] = {320.53125f, 240.53125f, Chance(0.3f) ? 100.0f : 0, 0};
    auto vs = std::make_shared<VertexShader>();
    auto& p = vs->program;
    bool dph = form == 1;
    Op position = In();
    if (form == 2) {
        // two bones by a0, weights in v1
        Ins arl;
        arl.mac = 13, arl.input = 2, arl.a = In(0);
        Emit(p, arl);
        for (uint32_t r = 0; r < 3; r++) {
            Ins d;
            d.mac = 7, d.constant = 120 + r, d.relative = 1, d.a = In(), d.b = Const(), d.temp = 2, d.mac_mask = 8u >> r;
            Emit(p, d);
        }
        arl.a = In(0x55);
        Emit(p, arl);
        for (uint32_t r = 0; r < 3; r++) {
            Ins d;
            d.mac = 7, d.constant = 120 + r, d.relative = 1, d.a = In(), d.b = Const(), d.temp = 3, d.mac_mask = 8u >> r;
            Emit(p, d);
        }
        Ins w;
        w.mac = 2, w.input = 1, w.a = Temp(2), w.b = In(0), w.temp = 4, w.mac_mask = 0xE;
        Emit(p, w);
        Ins x;
        x.mac = 4, x.input = 1, x.a = Temp(3), x.b = In(0x55), x.c = Temp(4), x.temp = 4, x.mac_mask = 0xE;
        Emit(p, x);
        position = Temp(4);
        dph = true;
    }
    if (form == 3) {
        // mul, mad, mad, mad over the columns
        for (uint32_t k = 0; k < 4; k++) {
            Ins i;
            i.mac = k ? 4 : 2, i.constant = 100 + k, i.a = In(k * 0x55), i.b = Const(), i.c = Temp(5), i.temp = 5;
            i.mac_mask = 0xF;
            if (k == 3) i.mac = 3, i.a = Temp(5), i.c = Const(), i.b = Temp(0);
            Emit(p, i);
        }
        Ins i;
        i.mac = 1, i.a = Temp(5), i.out_mask = 0xF;
        Emit(p, i);
    } else {
        for (uint32_t r = 0; r < 4; r++) {
            Ins i;
            i.mac = dph ? 6 : 7, i.constant = 96 + r, i.a = position, i.b = Const(), i.out_mask = 8u >> r;
            Emit(p, i);
        }
    }
    Ins colour;
    colour.mac = 1, colour.input = 3, colour.a = In(), colour.out = 3, colour.out_mask = 0xF;
    Emit(p, colour);
    Ins uv;
    uv.mac = 4, uv.input = 9, uv.constant = 110, uv.a = In(), uv.b = Const(), uv.c = Const(), uv.out = 9, uv.out_mask = 0xC;
    Emit(p, uv);
    Ins fog;
    fog.mac = 4, fog.constant = 111, fog.a = Temp(12, 0xFF), fog.b = Const(0), fog.c = Const(0x55), fog.out = 5, fog.out_mask = 8;
    Emit(p, fog);
    XdkEnd(p);
    sc->s.vs = vs;
    uint32_t pos = form == 4 ? 0x31 : form == 0 && Chance(0.3f) ? 0x16 : 0x32;
    auto type = [&](uint32_t r) { return r == 0 ? pos : r == 3 ? 0x40u : r == 9 ? 0x22u : r == 1 ? 0x22u : 0x22u; };
    uint32_t regs = 1 | 1 << 3 | 1 << 9 | (form == 2 ? 6 : 0);
    Declare(*sc, regs, type, vertices, [&](uint32_t r, uint32_t, uint8_t* at) {
        if (r == 2) {
            float f[2] = {float(Below(8) * 3), float(Below(8) * 3)};
            std::memcpy(at, f, 8);
        } else if (r == 1) {
            float f = Uniform(0, 1), w[2] = {f, 1 - f};
            std::memcpy(at, w, 8);
        } else if (r == 0 && pos == 0x32) {
            float f[3] = {Uniform(-2, 2), Uniform(-2, 2), Uniform(-2, 2)};
            std::memcpy(at, f, 12);
        } else {
            RandomElement(type(r), at, 0, 1);
        }
    });
    RandomFog(sc->s);
    Classify(*sc, vertices);
    Constants(*sc);
    return sc;
}

ScenePtr FixedTransformScene(uint32_t vertices = 48) {
    auto sc = std::make_unique<Scene>();
    State& s = sc->s;
    auto put = [&](size_t i, const Mat& m) { std::copy(m.begin(), m.end(), s.transforms[i].begin()); };
    put(2, View());
    put(3, Projection());
    put(256, World());
    for (size_t t = 0; t < 4; t++) put(16 + t, World());
    s.viewport = {Below(50), Below(50), 400 + Below(190), 300 + Below(130), 0, Chance(0.5f) ? 1.0f : 0.9f};
    for (float& f : s.material) f = Uniform(0, 1);
    s.material[16] = Uniform(1, 40);
    s.rs[kRsAmbient] = rng();
    s.rs[kRsLighting] = Chance(0.7f);
    s.rs[kRsSpecularEnable] = Chance(0.6f);
    s.rs[kRsLocalViewer] = Chance(0.5f);
    s.rs[kRsNormalizeNormals] = Chance(0.5f);
    s.rs[kRsColorVertex] = Chance(0.6f);
    for (uint32_t r : {kRsDiffuseMaterialSource, kRsSpecularMaterialSource, kRsAmbientMaterialSource, kRsEmissiveMaterialSource})
        s.rs[r] = Below(3);
    s.light_enable = Chance(0.3f) ? rng() & 255 : rng() & rng() & 255;
    for (auto& l : s.lights) {
        float f[26];
        for (float& x : f) x = Uniform(0, 1);
        for (int i = 13; i < 16; i++) f[i] = Uniform(-4, 4);
        for (int i = 16; i < 19; i++) f[i] = Uniform(-1, 1);
        f[19] = Uniform(5, 30);
        f[20] = Uniform(0.5f, 3);
        f[21] = Uniform(0, 1), f[22] = Uniform(0, 0.2f), f[23] = Uniform(0, 0.05f);
        f[24] = Uniform(0.2f, 0.8f), f[25] = f[24] + Uniform(0.1f, 0.8f);
        std::memcpy(l.data(), f, sizeof(f));
        l[0] = 1 + Below(3);
    }
    for (auto& t : s.tss) {
        t[kTssTexCoordIndex] = Below(4) | (Chance(0.5f) ? Below(4) : 0) << 16;
        t[kTssTextureTransformFlags] = Chance(0.5f) ? Below(5) | (Chance(0.4f) ? 0x100 : 0) : 0;
    }
    auto value = [&](uint32_t type, uint8_t* p) { RandomElement(type, p, -2, 2); };
    if (Chance(0.5f)) {
        uint32_t tex = Below(5), fvf = 0x2 | (Chance(0.8f) ? 0x10 : 0) | (Chance(0.5f) ? 0x40 : 0) | (Chance(0.5f) ? 0x80 : 0) | tex << 8;
        for (uint32_t i = 0; i < tex; i++) fvf |= Below(4) << (16 + i * 2);
        s.vs_handle = fvf;
        VertexShader layout;
        FvfInputs(fvf, layout);
        uint32_t stride = layout.stream_stride[0];
        uint8_t* data = AddStream(s, 0, stride, vertices);
        for (uint32_t v = 0; v < vertices; v++)
            for (const auto& in : layout.inputs)
                if (in.stream >= 0) value(in.type, data + v * stride + in.offset);
    } else {
        uint32_t regs = 1;
        for (uint32_t r : {2u, 3u, 4u, 5u, 9u, 10u, 11u, 12u})
            if (Chance(0.6f)) regs |= 1u << r;
        uint32_t types[16];
        for (uint32_t r = 0; r < 16; r++) types[r] = kTypes[Below(std::size(kTypes))];
        types[0] = Chance(0.7f) ? 0x32 : 0x31;
        Declare(*sc, regs, [&](uint32_t r) { return types[r]; }, vertices, [&](uint32_t r, uint32_t, uint8_t* p) { value(types[r], p); });
    }
    RandomFog(s);
    Classify(*sc, vertices);
    sc->sh.quad = Chance(0.3f);
    Constants(*sc, Chance(0.3f) ? 107 : 0);
    return sc;
}

// a quad over the whole target through the fixed transform: its far edges end half a pixel short
ScenePtr FixedQuadScene() {
    auto sc = std::make_unique<Scene>();
    State& s = sc->s;
    Mat id{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (size_t i : {size_t(2), size_t(3), size_t(256)}) std::copy(id.begin(), id.end(), s.transforms[i].begin());
    s.vs_handle = 0x2 | 0x40 | 1 << 8;
    uint32_t stride = 24;
    uint8_t* data = AddStream(s, 0, stride, 6);
    for (uint32_t v = 0; v < 6; v++) {
        uint32_t corner = std::array<uint32_t, 6>{0, 1, 2, 1, 2, 3}[v];
        float x = corner & 1 ? 639.5f / 320 - 1 : -0.5f / 320 - 1, y = corner & 2 ? 1 - 479.5f / 240 : 1 + 0.5f / 240;
        float f[6] = {x, y, 0.5f, 0, float(corner & 1), float(corner >> 1)};
        std::memcpy(data + v * stride, f, 24);
        kernel::W32(uint32_t(data - kernel::g_base) + v * stride + 12, rng());
    }
    Classify(*sc, 6);
    Constants(*sc);
    return sc;
}

ScenePtr PretransformedScene(uint32_t vertices = 24) {
    auto sc = std::make_unique<Scene>();
    State& s = sc->s;
    uint32_t tex = Below(5), fvf = 0x4 | (Chance(0.6f) ? 0x40 : 0) | (Chance(0.5f) ? 0x80 : 0) | tex << 8;
    for (uint32_t i = 0; i < tex; i++) fvf |= Below(4) << (16 + i * 2);
    s.vs_handle = fvf;
    VertexShader layout;
    FvfInputs(fvf, layout);
    uint32_t stride = layout.stream_stride[0];
    uint8_t* data = AddStream(s, 0, stride, vertices);
    for (uint32_t v = 0; v < vertices; v++) {
        for (size_t r = 1; r < 16; r++)
            if (layout.inputs[r].stream >= 0) RandomElement(layout.inputs[r].type, data + v * stride + layout.inputs[r].offset, -2, 2);
        constexpr float xs[] = {-0.5f, 639.5f, 639.5f, 100, 333.25f}, ys[] = {-0.5f, 479.5f, 479.5f, 55, 222.75f};
        float f[4] = {Chance(0.5f) ? xs[Below(5)] : Uniform(0, 640), Chance(0.5f) ? ys[Below(5)] : Uniform(0, 480), Uniform(0, 1),
                      Chance(0.1f) ? 0 : Uniform(0.01f, 1)};
        std::memcpy(data + v * stride, f, 16);
    }
    for (auto& t : s.tss) t[kTssTexCoordIndex] = Below(4);
    RandomFog(s);
    Classify(*sc, vertices);
    sc->sh.quad = Chance(0.5f);
    Constants(*sc, Chance(0.3f) ? 107 : 0);
    return sc;
}

// v0 of one type moved to oT0 and oPos, over every value a 16 bit or 8 bit lane takes
ScenePtr FormatScene(uint32_t type) {
    auto sc = std::make_unique<Scene>();
    auto vs = std::make_shared<VertexShader>();
    for (uint32_t out : {9u, 0u}) {
        Ins i;
        i.mac = 1, i.input = out == 9 ? 1 : 0, i.a = In(), i.out = out, i.out_mask = 0xF, i.last = out == 0;
        Emit(vs->program, i);
    }
    sc->s.vs = vs;
    uint32_t kind = type & 15;
    uint32_t vertices = kind == 1 || kind == 5 ? 65536 : kind == 0 || kind == 4 ? 4096 : 16384;
    Declare(*sc, 3, [&](uint32_t) { return type; }, vertices, [&](uint32_t, uint32_t v, uint8_t* p) {
        if (kind == 1 || kind == 5) {
            for (uint32_t i = 0; i < TypeSize(type) / 2; i++) {
                uint16_t x = uint16_t(v * (2 * i + 1) + i);
                std::memcpy(p + i * 2, &x, 2);
            }
        } else if (kind == 0 || kind == 4) {
            for (uint32_t i = 0; i < TypeSize(type); i++) p[i] = uint8_t(v * (2 * i + 1) + i);
        } else {
            RandomElement(type, p, -1000, 1000);
        }
    });
    Classify(*sc, vertices);
    Constants(*sc);
    char name[32];
    snprintf(name, sizeof(name), "type %02X", type);
    sc->label = name;
    return sc;
}

// one add or mad of which one lane is read
ScenePtr LaneScene(uint32_t mac, uint32_t lane, bool temps) {
    auto sc = std::make_unique<Scene>();
    auto vs = std::make_shared<VertexShader>();
    auto& p = vs->program;
    Ins i;
    i.mac = 1, i.input = 1, i.a = In(), i.temp = 2, i.mac_mask = 0xF;
    Emit(p, i);
    i.input = 2, i.temp = 3;
    Emit(p, i);
    Ins a;
    a.mac = mac, a.input = 1, a.a = temps ? Temp(2) : In(), a.b = In(), a.c = Temp(3), a.out = 9, a.out_mask = 8u >> lane;
    Emit(p, a);
    Ins m;
    m.mac = 1, m.a = In(), m.out_mask = 0xF, m.last = 1;
    Emit(p, m);
    sc->s.vs = vs;
    Declare(*sc, 7, [](uint32_t) { return 0x42u; }, 24, [](uint32_t, uint32_t, uint8_t* at) { RandomElement(0x42, at); });
    Classify(*sc, 24);
    Constants(*sc);
    sc->label = std::string(mac == 3 ? "add" : "mad") + " lane " + "xyzw"[lane] + (temps ? " of temps" : " of inputs");
    return sc;
}

// rcc keeps the sign bit of its operand, also of a zero and an infinity (2.14.1.10.19 of NV_vertex_program1_1)
ScenePtr RccScene() {
    constexpr float kLargest = 0x1p64f, kSmallest = 0x1p-64f;
    constexpr float kOperands[] = {0.0f, -0.0f, INFINITY, -INFINITY, 1, -1, 4, -4};
    auto sc = std::make_unique<Scene>();
    auto vs = std::make_shared<VertexShader>();
    Emit(vs->program, {.ilu = 3, .input = 1, .c = In(0), .out_mask = 0xF, .out = 9, .out_ilu = 1});
    Emit(vs->program, {.mac = 1, .a = In(), .out_mask = 0xF, .last = 1});
    sc->s.vs = vs;
    sc->tc0_x = {kLargest, -kLargest, kSmallest, -kSmallest, 1, -1, 0.25f, -0.25f};
    uint32_t vertices = uint32_t(std::size(kOperands));
    Declare(*sc, 3, [](uint32_t) { return 0x42u; }, vertices, [&](uint32_t r, uint32_t v, uint8_t* at) {
        float x = r == 1 ? kOperands[v] : 1;
        float f[4] = {x, x, x, x};
        std::memcpy(at, f, sizeof(f));
    });
    Classify(*sc, vertices);
    Constants(*sc);
    sc->label = "rcc";
    return sc;
}

// a product with a zero is +0, also with an infinity or a negative factor (2.14.1.11 of NV_vertex_program)
struct ZeroProduct {
    const char* name;
    uint32_t mac, lane;
    std::array<float, 4> a, b;
    bool reciprocal;  // rcc of the result, which shows the sign of a zero
    float want;
};
constexpr uint32_t kDp3 = 5, kDph = 6, kDp4 = 7, kDst = 8;
constexpr ZeroProduct kZeroProducts[] = {
    {"dp3 with infinities", kDp3, 0, {0, 2, -0.0f, 1}, {INFINITY, 3, -INFINITY, 1}, false, 6},
    {"dph with infinities", kDph, 0, {0, 2, -0.0f, 9}, {INFINITY, 3, -INFINITY, 5}, false, 11},
    {"dp4 with infinities", kDp4, 0, {0, 2, -0.0f, 0}, {INFINITY, 3, -INFINITY, INFINITY}, false, 6},
    {"dst with an infinity", kDst, 1, {1, 0, 7, 1}, {1, INFINITY, 1, 5}, false, 0},
    {"rcc of dp3 with negative factors", kDp3, 0, {0, 0, 0, 0}, {-1, -1, -1, -1}, true, 0x1p64f},
    {"rcc of dph with negative factors", kDph, 0, {0, 0, 0, 0}, {-1, -1, -1, -0.0f}, true, 0x1p64f},
    {"rcc of dp4 with negative factors", kDp4, 0, {0, 0, 0, 0}, {-1, -1, -1, -1}, true, 0x1p64f},
    {"rcc of dst with a negative factor", kDst, 1, {0, 0, 0, 0}, {-1, -1, -1, -1}, true, 0x1p64f},
};

ScenePtr ZeroProductScene(const ZeroProduct& z) {
    constexpr uint32_t kConstant = 141, kProduct = 2, kTc0 = 9, kVertices = 3;
    auto sc = std::make_unique<Scene>();
    auto vs = std::make_shared<VertexShader>();
    Op lane = Temp(kProduct, z.lane * 0x55);
    Emit(vs->program, {.mac = z.mac, .constant = kConstant, .input = 1, .a = In(), .b = Const(), .mac_mask = 0xF, .temp = kProduct});
    if (z.reciprocal) Emit(vs->program, {.ilu = 3, .c = lane, .out_mask = 0xF, .out = kTc0, .out_ilu = 1});
    else Emit(vs->program, {.mac = 1, .a = lane, .out_mask = 0xF, .out = kTc0});
    Emit(vs->program, {.mac = 1, .a = In(), .out_mask = 0xF, .last = 1});
    sc->s.vs = vs;
    std::memcpy(sc->s.vsc[kConstant].data(), z.b.data(), sizeof(z.b));
    sc->tc0_x.assign(kVertices, z.want);
    Declare(*sc, 3, [](uint32_t) { return 0x42u; }, kVertices, [&](uint32_t r, uint32_t, uint8_t* at) {
        std::array<float, 4> position{1, 1, 1, 1};
        std::memcpy(at, r == 1 ? z.a.data() : position.data(), sizeof(position));
    });
    Classify(*sc, kVertices);
    Constants(*sc);
    sc->label = z.name;
    return sc;
}

// a vertex state in the format of tests/shader_oracle
ScenePtr VertexState(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string line, name, token;
    auto sc = std::make_unique<Scene>();
    auto vs = std::make_shared<VertexShader>();
    Assembled& a = sc->a;
    std::map<uint32_t, std::vector<uint8_t>> raw;
    std::map<uint32_t, uint32_t> formats;
    uint32_t count = 1;
    std::vector<uint32_t> w;
    while (std::getline(in, line)) {
        std::istringstream t(line);
        t >> name;
        if (name == "kind") {
            t >> token;
            if (token != "vertex") return nullptr;
            continue;
        }
        w.clear();
        if (name == "input") {
            uint32_t v, r, f;
            t >> std::hex >> v >> r >> f >> token;
            count = std::max(count, v + 1);
            raw[r].resize(size_t(count) * 16);
            formats[r] = f;
            for (size_t i = 0; i * 2 + 1 < token.size(); i++) raw[r][v * 16 + i] = uint8_t(std::stoul(token.substr(i * 2, 2), nullptr, 16));
            continue;
        }
        while (t >> token) w.push_back(uint32_t(std::stoul(token, nullptr, 16)));
        if (name == "regs") a.regs = uint16_t(w[0]);
        if (name == "decode") a.decode = uint64_t(w[0]) << 32 | w[1];
        if (name == "program") vs->program = w;
        if (name == "constants") std::memcpy(sc->s.vsc.data(), w.data(), sizeof(sc->s.vsc));
    }
    uint32_t given = 0;
    for (auto& [r, bytes] : raw) given |= 1u << r;
    if (given != a.regs) {
        printf("skipped: %s does not hold the bytes of each register\n", path.c_str());
        return nullptr;
    }
    for (auto& [r, bytes] : raw) {
        bytes.resize(size_t(count) * 16);
        a.gathered[a.buffer_count] = bytes;
        a.elements[r] = {uint8_t(formats[r]), uint8_t(a.buffer_count), 0};
        a.buffers[a.buffer_count] = {a.gathered[a.buffer_count].data(), count * 16, 16};
        a.buffer_count++;
    }
    a.vertex_count = count;
    a.draw_count = count;
    sc->s.vs = vs;
    sc->s.vs_handle = 0x1001;
    sc->sh = ClassifyShaders(sc->s, a, count);
    sc->sh.quad = false;
    Constants(*sc);
    sc->label = path.stem().string();
    return sc;
}

std::vector<std::filesystem::path> StateFiles(const std::string& folder) {
    std::vector<std::filesystem::path> files;
    std::error_code missing;
    for (auto& e : std::filesystem::recursive_directory_iterator(folder, missing))
        if (e.path().extension() == ".state") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    return files;
}

template <typename F>
auto ReadStates(const std::vector<std::filesystem::path>& files, F read) {
    std::vector<decltype(read(files[0]))> states;
    for (auto& file : files)
        if (auto state = read(file)) states.push_back(std::move(state));
    return states;
}

// ---------------------------------------------------------------- vertex runs

constexpr uint32_t kSinkBytes = 164;
constexpr uint32_t kSinkFloats = 37;

std::string SinkWrapper(const std::string& input, bool quad) {
    std::string s = "RWByteAddressBuffer sink : register(u20);\nVOut main(" + input + "uint sink_id : SV_VertexID) {\n    VOut o = inner(" +
                    (input.empty() ? "sink_id" : "i") + ");\n    uint at = sink_id * 164;\n";
    const char* fields[] = {"pos", "d0", "d1", "b0", "b1", "tc0", "tc1", "tc2", "tc3"};
    for (int i = 0; i < 9; i++) s += "    sink.Store4(at + " + std::to_string(i * 16) + ", asuint(o." + fields[i] + "));\n";
    s += "    sink.Store(at + 144, asuint(o.fogamt));\n";
    if (quad) s += "    sink.Store4(at + 148, asuint(o.e));\n";
    return s + "    return o;\n}\n";
}

// glslang folds a comparison of two constant vectors to its first lane: the missing inputs read from the constants then
std::string Unfolded(std::string s) {
    for (const char* lit : {"(float4(0,0,0,1)).", "(float4(1,1,1,1))."}) {
        std::string to = std::string("(ext + ") + (lit + 1);
        for (size_t p = 0; (p = s.find(lit, p)) != std::string::npos; p += to.size()) s.replace(p, strlen(lit), to);
    }
    return s;
}

std::string SpecialisedVertex(const Scene& sc) {
    std::string src = ReversedDepthHlsl(VertexHlsl(sc.s, sc.a, sc.sh));
    src = Unfolded(std::move(src));
    return sc.sh.quad ? QuadHlsl(std::move(src)) : src;
}

std::string Sinking(std::string src, bool quad) {
    size_t at = src.find("VOut main(");
    size_t open = at + 10;
    std::string param = src.substr(open, src.find(')', open) - open);
    src.replace(at, 10, "VOut inner(");
    std::string input = param.starts_with("VRaw") ? "VRaw i, " : param.starts_with("VIn") ? "VIn i, " : "";
    return src + SinkWrapper(input, quad);
}

void VertexInput(const Assembled& a, PipelineDesc& d) {
    auto format = [](uint32_t f) {
        switch (f) {
            case DXGI_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
            case DXGI_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
            case DXGI_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
            case DXGI_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
            case DXGI_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
            case DXGI_FORMAT_R16_SNORM: return VK_FORMAT_R16_SNORM;
            case DXGI_FORMAT_R16G16_SNORM: return VK_FORMAT_R16G16_SNORM;
            case DXGI_FORMAT_R16G16B16A16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
            case DXGI_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
            case DXGI_FORMAT_R8G8_UNORM: return VK_FORMAT_R8G8_UNORM;
            case DXGI_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
            case DXGI_FORMAT_R16_SINT: return VK_FORMAT_R16_SINT;
            case DXGI_FORMAT_R16G16_SINT: return VK_FORMAT_R16G16_SINT;
            case DXGI_FORMAT_R16G16B16A16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
            case DXGI_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
            default: return VK_FORMAT_UNDEFINED;
        }
    };
    for (uint32_t r = 0; r < 16; r++) {
        if (!(a.regs >> r & 1)) continue;
        const auto& e = a.elements[r];
        d.attrs.push_back({uint32_t(d.attrs.size()), e.buffer, format(e.format), e.offset});
    }
    for (uint32_t b = 0; b < a.buffer_count; b++) d.binds.push_back({b, 0, VK_VERTEX_INPUT_RATE_VERTEX});
}

double Difference(float a, float b) {
    if (std::memcmp(&a, &b, 4) == 0) return 0;
    if (std::isnan(a) && std::isnan(b)) return 0;
    if (!std::isfinite(a) || !std::isfinite(b)) return INFINITY;
    return std::fabs(double(a) - b) / std::max({1.0, std::fabs(double(a)), std::fabs(double(b))});
}

struct SceneDraw {
    Binds binds;
    VkBuffer buffers[16];
    VkDeviceSize offsets[16], strides[16];
    Slice index;
    bool ok = false;
};

// the draw's constants and vertices; the stand-in's copy of each stream starts at any byte
SceneDraw Upload(Buffer& up, const Scene& sc) {
    SceneDraw d;
    Slice vc = g.Take(up, sizeof(sc.s.vsc)), dc = g.Take(up, sizeof(sc.dc)), si = g.Take(up, sizeof(StandInConstants));
    std::memcpy(vc.cpu, sc.s.vsc.data(), sizeof(sc.s.vsc));
    std::memcpy(dc.cpu, &sc.dc, sizeof(sc.dc));
    StandInStreams streams{};
    for (uint32_t i = 0; i < sc.a.buffer_count; i++) {
        const VertexBuffer& b = sc.a.buffers[i];
        Slice v = g.Take(up, b.bytes + 16), u = g.Take(up, b.bytes + 32);
        std::memcpy(v.cpu, b.src, b.bytes);
        uint32_t skew = rng() % 8;
        std::memcpy(u.cpu + skew, b.src, b.bytes);
        d.buffers[i] = up.buffer;
        d.offsets[i] = v.offset;
        d.strides[i] = b.stride;
        streams.offset[i] = uint32_t(u.offset + skew);
        streams.stride[i] = b.stride;
    }
    PixelKey pk;
    pk.quad = sc.sh.quad;
    auto out = std::make_unique<StandInConstants>();
    d.ok = FillStandIn(sc.s, sc.a, sc.sh, pk, streams, *out);
    std::memcpy(si.cpu, out.get(), sizeof(*out));
    d.binds.ubo[0] = {up.buffer, vc.offset, sizeof(sc.s.vsc)};
    d.binds.ubo[1] = {up.buffer, dc.offset, sizeof(sc.dc)};
    d.binds.ubo[2] = {up.buffer, si.offset, sizeof(StandInConstants)};
    d.binds.vertices = {up.buffer, 0, VK_WHOLE_SIZE};
    return d;
}

// the decode of tests/shader_oracle/host.cpp
void DecodeInput(uint32_t format, uint32_t decode, const uint8_t* p, float* v) {
    v[0] = v[1] = v[2] = 0, v[3] = 1;
    auto floats = [&](int n) { std::memcpy(v, p, size_t(n) * 4); };
    auto bytes = [&](int n) { for (int i = 0; i < n; i++) v[i] = p[i] / 255.0f; };
    auto shorts = [&](int n, bool norm) {
        for (int i = 0; i < n; i++) {
            int16_t s;
            std::memcpy(&s, p + i * 2, 2);
            v[i] = norm ? std::max(s / 32767.0f, -1.0f) : float(s);
        }
    };
    switch (format) {
        case DXGI_FORMAT_R32_FLOAT: floats(1); break;
        case DXGI_FORMAT_R32G32_FLOAT: floats(2); break;
        case DXGI_FORMAT_R32G32B32_FLOAT: floats(3); break;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: floats(4); break;
        case DXGI_FORMAT_B8G8R8A8_UNORM: bytes(4); std::swap(v[0], v[2]); break;
        case DXGI_FORMAT_R8_UNORM: bytes(1); break;
        case DXGI_FORMAT_R8G8_UNORM: bytes(2); break;
        case DXGI_FORMAT_R8G8B8A8_UNORM: bytes(4); break;
        case DXGI_FORMAT_R16_SNORM: shorts(1, true); break;
        case DXGI_FORMAT_R16G16_SNORM: shorts(2, true); break;
        case DXGI_FORMAT_R16G16B16A16_SNORM: shorts(4, true); break;
        case DXGI_FORMAT_R16_SINT: shorts(1, false); break;
        case DXGI_FORMAT_R16G16_SINT: shorts(2, false); break;
        case DXGI_FORMAT_R16G16B16A16_SINT: shorts(4, false); break;
        case DXGI_FORMAT_R32_UINT: {
            uint32_t u;
            std::memcpy(&u, p, 4);
            v[0] = std::max(float(int32_t(u << 21) >> 21) / 1023, -1.0f);
            v[1] = std::max(float(int32_t(u << 10) >> 21) / 1023, -1.0f);
            v[2] = std::max(float(int32_t(u) >> 22) / 511, -1.0f);
            break;
        }
    }
    if (decode == kDecodeW1 || decode == kDecodeIntW1) v[3] = 1;
    if (decode == kDecodeFloat2H) v[3] = v[2], v[2] = 0;
}

void LoadReference(const Scene& sc) {
    const uint32_t empty[4] = {};
    const auto& p = sc.s.vs->program;
    for (uint32_t slot = 0; slot < NV2A_VSH_SLOTS; slot++) nv2a_vsh_set_instruction(slot, slot * 4 < p.size() ? &p[slot * 4] : empty);
    for (uint32_t i = 0; i < 192; i++) nv2a_vsh_set_constant(i, sc.s.vsc[i].data());
    nv2a_vsh_set_cxt_write(0);
    nv2a_vsh_set_start_slot(0);
}

// the decoded program on the CPU: true when a value it computes is infinite, not a number or past 1e15
bool Overflows(const StandInConstants& k, const Scene& sc, const float (&in)[16][4], float (&reg)[40][4]) {
    std::memset(reg, 0, sizeof(reg));
    for (int r : {13, 14, 17, 18, 19, 20, 21, 22}) reg[r][3] = 1;
    std::memcpy(reg[24], in, sizeof(in));
    int a0 = 0;
    bool bad = false;
    for (uint32_t n = 0; n < k.vertex[1]; n++) {
        const uint32_t* w = k.program[n];
        float o[3][4], mr[4] = {}, ir[4] = {};
        for (int i = 0; i < 3; i++) {
            uint32_t x = w[1 + i];
            int at = int(x & 255) + (x >> 17 & 1 ? a0 : 0);
            const float* v = x >> 16 & 1 ? sc.s.vsc[size_t(std::clamp(at, 0, 191))].data() : reg[x & 63];
            for (int l = 0; l < 4; l++) o[i][l] = v[x >> (14 - l * 2) & 3] * (x >> 31 ? -1.0f : 1.0f);
        }
        const float *a = o[0], *b = o[1], *c = o[2];
        uint32_t mac = w[0] & 31, ilu = w[0] >> 5 & 7;
        for (int l = 0; l < 4; l++) {
            float dot3 = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            float dst[4] = {1, a[1] * b[1], a[2], b[3]};
            switch (mac) {
                case 1: case 13: mr[l] = a[l]; break;
                case 2: mr[l] = a[l] * b[l]; break;
                case 3: mr[l] = a[l] + c[l]; break;
                case 4: mr[l] = a[l] * b[l] + c[l]; break;
                case 5: mr[l] = dot3; break;
                case 6: mr[l] = dot3 + b[3]; break;
                case 7: mr[l] = dot3 + a[3] * b[3]; break;
                case 8: mr[l] = dst[l]; break;
                case 9: mr[l] = std::min(a[l], b[l]); break;
                case 10: mr[l] = std::max(a[l], b[l]); break;
                case 11: mr[l] = a[l] < b[l]; break;
                case 12: mr[l] = a[l] >= b[l]; break;
            }
            float m = std::fabs(c[0]), e = std::floor(std::log2(m));
            float exps[4] = {std::exp2(std::floor(c[0])), c[0] - std::floor(c[0]), std::exp2(c[0]), 1};
            float logs[4] = {e, m / std::exp2(e), std::log2(m), 1};
            float lits[4] = {1, std::max(c[0], 0.0f), c[0] > 0 ? std::pow(std::max(c[1], 0.0f), std::clamp(c[3], -128.0f, 128.0f)) : 0, 1};
            switch (ilu) {
                case 1: ir[l] = c[l]; break;
                case 2: case 3: ir[l] = 1 / c[0]; break;
                case 4: ir[l] = 1 / std::sqrt(m); break;
                case 5: ir[l] = exps[l]; break;
                case 6: ir[l] = logs[l]; break;
                case 7: ir[l] = lits[l]; break;
            }
        }
        for (float v : mr) bad |= !(std::fabs(v) < 1e15f);
        for (float v : ir) bad |= !(std::fabs(v) < 1e15f);
        if (mac == 13) a0 = int(std::floor(mr[0] + 1e-3f));
        const float* from[] = {mr, ir, w[0] >> 10 & 1 ? ir : mr};
        for (int i = 0; i < 3; i++)
            for (int l = 0; l < 4; l++)
                if (w[1 + i] >> (29 - l) & 1) reg[w[1 + i] >> 20 & 63][l] = from[i][l];
    }
    return bad;
}

bool PositionOff(const float* ours, const float* spec) {
    for (int lane = 0; lane < 4; lane++)
        if (std::isnan(ours[lane]) && std::isnan(spec[lane])) return false;
    return std::memcmp(ours, spec, 16) != 0;
}

bool OnlyLowPositionBitsOff(const float* ours, const float* spec) {
    for (int lane = 0; lane < 4; lane++)
        if (Difference(ours[lane], spec[lane]) > 1e-5) return false;
    return PositionOff(ours, spec);
}

enum Verdict { kAgree, kStandInRight, kSpecialisedRight, kNeither, kNotFinite, kPositionBitsOff, kVerdicts };
// fogfactor of runtime/gpu/shaders.cpp on the CPU
float FogFactor(const float (&fog)[4], float d) {
    if (fog[3] == 3) return (fog[1] - d) / (fog[1] - fog[0]);
    if (fog[3] == 1) return std::exp(-d * fog[2]);
    if (fog[3] == 2) return std::exp(-(d * fog[2]) * (d * fog[2]));
    return 1;
}

// the reference program of tests/shader_oracle on one vertex, against both outputs, in the lanes where they differ
Verdict Judge(const Scene& sc, uint32_t vertex, const float* ours, const float* spec) {
    float in[16][4];
    for (uint32_t r = 0; r < 16; r++) {
        float unset[4] = {r == 3 ? 1.0f : 0, r == 3 ? 1.0f : 0, r == 3 ? 1.0f : 0, 1};
        std::memcpy(in[r], unset, 16);
        if (!(sc.a.regs >> r & 1)) continue;
        const auto& e = sc.a.elements[r];
        const auto& b = sc.a.buffers[e.buffer];
        DecodeInput(e.format, uint32_t(sc.a.decode >> (r * 4)) & 15, b.src + size_t(vertex) * b.stride + e.offset, in[r]);
    }
    auto decoded = std::make_unique<StandInConstants>();
    FillStandIn(sc.s, sc.a, sc.sh, {}, {}, *decoded);
    float reg[40][4];
    if (Overflows(*decoded, sc, in, reg)) return kNotFinite;
    Nv2aVshOutput ref{};
    if (!nv2a_vsh_run(in, &ref)) return kNeither;
    float want[41];
    std::fill(std::begin(want), std::end(want), NAN);
    bool judged[41] = {};
    for (int i = 0; i < 4; i++) {
        want[4 + i] = std::clamp(ref.d0[i], 0.0f, 1.0f);
        want[8 + i] = std::clamp(ref.d1[i], 0.0f, 1.0f);
        judged[4 + i] = judged[8 + i] = true;
    }
    for (int i = 0; i < 8; i++) want[12 + i] = std::clamp(reg[17 + i / 4][i % 4], 0.0f, 1.0f), judged[12 + i] = true;
    for (int i = 0; i < 16; i++) want[20 + i] = ref.tex[i / 4][i % 4], judged[20 + i] = true;
    // from the decoded program: the reference writes oFog lane by lane
    want[36] = FogFactor(sc.dc.fog, reg[15][0]);
    judged[36] = std::fabs(want[36]) < 1e15f;  // a larger fog must not end the judgement of the other outputs
    float w = ref.pos[3] == 0 ? 1 : std::copysign(std::clamp(std::fabs(ref.pos[3]), 5.42101e-20f, 1.84467e+19f), ref.pos[3]);
    want[0] = (ref.pos[0] * 2 / sc.dc.surf[0] - 1) * (1 - sc.dc.sides[0]) * w;
    want[1] = (1 - ref.pos[1] * 2 / sc.dc.surf[1]) * w;
    want[3] = w;
    judged[0] = judged[1] = judged[3] = true;
    bool stand_in = true, specialised = true, any = false;
    for (int i = 0; i < 37; i++) {
        if (!judged[i] || Difference(ours[i], spec[i]) <= 1e-5) continue;
        if (!std::isfinite(want[i]) || std::fabs(want[i]) > 1e15) return kNotFinite;
        any = true;
        stand_in &= Difference(ours[i], want[i]) < 1e-4;
        specialised &= Difference(spec[i], want[i]) < 1e-4;
    }
    if (OnlyLowPositionBitsOff(ours, spec)) return kPositionBitsOff;
    if (!any) return kAgree;
    if (stand_in) return kStandInRight;
    return specialised ? kSpecialisedRight : kNeither;
}

enum class Excuses { Nothing, Discards, LowerRgb };
struct KnownDifference {
    Excuses excuses = Excuses::Nothing;
    const char* text = "";
};

struct Group {
    const char* name;
    KnownDifference known{};
    size_t known_off = 0;
    size_t states = 0, samples = 0, positions_off = 0, values_off = 0, unlike = 0, states_off = 0;
    double worst = 0;
    std::string worst_label;
    int shown = 0;
    bool wrong = false;
    size_t mux_states = 0, mux_off = 0;
    size_t drawn = 0, never_ran = 0;
    int verdicts[kVerdicts] = {};
};
std::vector<Group> groups;

void Finish(Group gr, bool wrong) {
    gr.wrong = wrong || gr.never_ran || !gr.drawn;
    if (gr.wrong) failures++;
    groups.push_back(std::move(gr));
}

VkPipeline stand_in_sink = VK_NULL_HANDLE;

constexpr int kUnwritten = 0xEE;

bool Ran(const uint8_t* vertex) {
    return std::any_of(vertex, vertex + kSinkBytes, [](uint8_t b) { return b != kUnwritten; });
}

enum class Differences { Fail, AreJudged };
constexpr size_t kStatesPerCompilerDefect = 25;

void RunVertexGroup(const char* name, std::vector<ScenePtr> scenes, Differences differences = Differences::Fail) {
    Group gr{name};
    PipelineDesc pd;
    pd.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    if (!stand_in_sink) {
        pd.vs = CompileModule(Sinking(StandInVertexHlsl(), true), "vs_6_0");
        if (!pd.vs) exit(2);
        stand_in_sink = g.MakePipeline(pd);
    }
    std::vector<VkPipeline> pipelines(scenes.size());
    Parallel(scenes.size(), [&](size_t i) {
        PipelineDesc d = pd;
        d.vs = CompileModule(Sinking(SpecialisedVertex(*scenes[i]), scenes[i]->sh.quad), "vs_6_0");
        if (!d.vs) return;
        VertexInput(scenes[i]->a, d);
        pipelines[i] = g.MakePipeline(d);
        vkDestroyShaderModule(g.device, d.vs, nullptr);
    });
    VkDeviceSize up_bytes = 1 << 20, sink_bytes = 1 << 20;
    for (auto& sc : scenes) {
        up_bytes += 16384 + sizeof(StandInConstants);
        for (uint32_t b = 0; b < sc->a.buffer_count; b++) up_bytes += 2 * sc->a.buffers[b].bytes + 1024;
        up_bytes += sc->a.vertex_count * 4 + 256;
        sink_bytes += 2 * (VkDeviceSize(sc->a.vertex_count) * kSinkBytes + 512);
    }
    Buffer up = g.MakeBuffer(up_bytes), sink = g.MakeBuffer(sink_bytes);
    std::vector<Slice> ours(scenes.size()), refs(scenes.size());
    g.Run([&](VkCommandBuffer cb) {
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {16, 16}};
        ri.layerCount = 1;
        vkCmdBeginRendering(cb, &ri);
        VkViewport vp{0, 0, 16, 16, 0, 1};
        VkRect2D rect{{0, 0}, {16, 16}};
        for (size_t i = 0; i < scenes.size(); i++) {
            const Scene& sc = *scenes[i];
            SceneDraw d = Upload(up, sc);
            if (!d.ok || !pipelines[i]) {
                fprintf(stderr, "%s %zu: no stand-in or no specialised pipeline\n", name, i);
                failures++;
                continue;
            }
            uint32_t n = sc.a.vertex_count, bias = rng() % 2 ? 7 : 0;
            Slice ix = g.Take(up, n * 4);
            for (uint32_t v = 0; v < n; v++) reinterpret_cast<uint32_t*>(ix.cpu)[v] = v + bias;
            for (Slice* out : {&refs[i], &ours[i]}) {
                *out = g.Take(sink, VkDeviceSize(n) * kSinkBytes);
                std::memset(out->cpu, kUnwritten, size_t(n) * kSinkBytes);
                d.binds.sink = {sink.buffer, out->offset, VkDeviceSize(n) * kSinkBytes};
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, out == &ours[i] ? stand_in_sink : pipelines[i]);
                vkCmdSetViewport(cb, 0, 1, &vp);
                vkCmdSetScissor(cb, 0, 1, &rect);
                g.Bind(cb, d.binds);
                if (out == &refs[i]) vkCmdBindVertexBuffers2(cb, 0, sc.a.buffer_count, d.buffers, d.offsets, nullptr, d.strides);
                vkCmdBindIndexBuffer(cb, up.buffer, ix.offset, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(cb, n, 1, 0, -int32_t(bias), 0);
            }
        }
        vkCmdEndRendering(cb);
    });
    const char* fields[] = {"pos", "d0", "d1", "b0", "b1", "tc0", "tc1", "tc2", "tc3", "fog", "e"};
    std::map<std::string, size_t> by_label;
    for (size_t i = 0; i < scenes.size(); i++) {
        if (!ours[i].cpu) continue;
        const Scene& sc = *scenes[i];
        gr.states++;
        std::string label = sc.label.empty() ? "state " + std::to_string(i) : sc.label;
        uint32_t floats = kSinkFloats + (sc.sh.quad ? 4 : 0);
        bool state_off = false, state_position_off = false;
        for (uint32_t v = 0; v < sc.a.vertex_count; v++) {
            if (!Ran(ours[i].cpu + size_t(v) * kSinkBytes) || !Ran(refs[i].cpu + size_t(v) * kSinkBytes)) {
                gr.never_ran++;
                continue;
            }
            gr.drawn++;
            float o[41], r[41];
            std::memcpy(o, ours[i].cpu + size_t(v) * kSinkBytes, kSinkBytes);
            std::memcpy(r, refs[i].cpu + size_t(v) * kSinkBytes, kSinkBytes);
            gr.samples++;
            if (!sc.tc0_x.empty()) {
                constexpr uint32_t kTc0X = 20;
                float want = sc.tc0_x[v];
                auto is_off = [&](float got) { return want == 0 ? got != 0 : !(std::fabs(got / want - 1) < 1e-5f); };
                if (is_off(o[kTc0X]) || is_off(r[kTc0X])) {
                    gr.unlike++;
                    printf("  %s vertex %u tc0.x: stand-in %.9g specialised %.9g, want %.9g\n", label.c_str(), v, o[kTc0X], r[kTc0X], want);
                }
            }
            bool position_off = PositionOff(o, r);
            gr.positions_off += position_off;
            state_position_off |= position_off;
            bool off = position_off;
            for (uint32_t k = 0; k < floats; k++) {
                double diff = Difference(o[k], r[k]);
                if (diff == 0 && std::memcmp(&o[k], &r[k], 4) == 0) continue;
                if (std::isnan(o[k]) && std::isnan(r[k])) continue;
                gr.values_off++;
                state_off |= diff > 1e-5;
                if (diff == INFINITY) gr.unlike++;
                else if (diff > gr.worst) gr.worst = diff, gr.worst_label = label + " " + (k < 37 ? fields[k / 4] : "e");
                if ((diff > 1e-5 || k < 4) && gr.shown < show) {
                    gr.shown++;
                    Save(std::string(name) + " " + std::to_string(i), SpecialisedVertex(sc));
                    const char* f = k < 36 ? fields[k / 4] : k == 36 ? "fog" : "e";
                    uint32_t lane = k < 36 ? k % 4 : k == 36 ? 0 : k - 37;
                    printf("  %s vertex %u %s.%u: stand-in %.9g specialised %.9g (%08X %08X)%s\n", label.c_str(), v, f, lane, o[k], r[k],
                           ToBits(o[k]), ToBits(r[k]), sc.sh.quad ? " quad" : "");
                }
                off = true;
            }
            if (off && !sc.label.empty()) by_label[label]++;
        }
        gr.states_off += state_off;
        if ((state_off || state_position_off) && differences == Differences::AreJudged) {
            LoadReference(sc);
            int seen[kVerdicts] = {};
            for (uint32_t v = 0; v < sc.a.vertex_count; v++) {
                float o[41], r[41];
                std::memcpy(o, ours[i].cpu + size_t(v) * kSinkBytes, kSinkBytes);
                std::memcpy(r, refs[i].cpu + size_t(v) * kSinkBytes, kSinkBytes);
                seen[Judge(sc, v, o, r)]++;
            }
            Verdict v = seen[kSpecialisedRight] ? kSpecialisedRight : seen[kNeither] ? kNeither : seen[kPositionBitsOff] ? kPositionBitsOff
                        : seen[kStandInRight] ? kStandInRight : seen[kNotFinite] ? kNotFinite : kAgree;
            gr.verdicts[v]++;
        }
    }
    for (auto& [label, count] : by_label) printf("  %s: %zu vertices differ\n", label.c_str(), count);
    g.Free(up);
    g.Free(sink);
    for (VkPipeline p : pipelines) vkDestroyPipeline(g.device, p, nullptr);
    bool wrong = gr.worst > 1e-4 || gr.unlike || gr.positions_off;
    if (differences == Differences::AreJudged) {
        size_t defects = size_t(gr.verdicts[kStandInRight]);
        bool stand_in_wrong =
            gr.verdicts[kSpecialisedRight] || gr.verdicts[kNeither] || gr.verdicts[kPositionBitsOff] || gr.verdicts[kAgree];
        wrong = stand_in_wrong || defects * kStatesPerCompilerDefect > gr.states;
    }
    Finish(std::move(gr), wrong);
}

// ---------------------------------------------------------------- depth EQUAL

const char* kOnePixel = "float4 main() : SV_Target { return 1; }\n";
const char* kTwoPixel = "float4 main() : SV_Target { return 2; }\n";

void RunEqualGroup(const char* name, std::vector<ScenePtr> scenes) {
    constexpr uint32_t W = 640, H = 480;
    Group gr{name};
    VkShaderModule stand_in = CompileModule(StandInVertexHlsl(), "vs_6_0");
    VkShaderModule one = CompileModule(kOnePixel, "ps_6_0"), two = CompileModule(kTwoPixel, "ps_6_0");
    auto describe = [&](VkShaderModule vs, VkShaderModule ps, bool equal) {
        PipelineDesc d;
        d.vs = vs, d.ps = ps;
        d.color = VK_FORMAT_R32_SFLOAT;
        d.depth = VK_FORMAT_D32_SFLOAT;
        d.compare = equal ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_GREATER_OR_EQUAL;
        d.depth_write = !equal;
        return d;
    };
    VkPipeline stand_first = g.MakePipeline(describe(stand_in, one, false)), stand_second = g.MakePipeline(describe(stand_in, two, true));
    std::vector<VkPipeline> first(scenes.size()), second(scenes.size());
    Parallel(scenes.size(), [&](size_t i) {
        VkShaderModule vs = CompileModule(SpecialisedVertex(*scenes[i]), "vs_6_0");
        if (!vs) return;
        PipelineDesc a = describe(vs, one, false), b = describe(vs, two, true);
        VertexInput(scenes[i]->a, a);
        VertexInput(scenes[i]->a, b);
        first[i] = g.MakePipeline(a);
        second[i] = g.MakePipeline(b);
        vkDestroyShaderModule(g.device, vs, nullptr);
    });
    Image color = g.MakeImage(VK_FORMAT_R32_SFLOAT, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Image depth = g.MakeImage(VK_FORMAT_D32_SFLOAT, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    Buffer read = g.MakeBuffer(W * H * 4), up = g.MakeBuffer(8 << 20);
    for (size_t i = 0; i < scenes.size() * 2; i++) {
        const Scene& sc = *scenes[i / 2];
        bool stand_in_first = i & 1;
        if (!first[i / 2]) continue;
        up.used = 0;
        SceneDraw d = Upload(up, sc);
        const Assembled& a = sc.a;
        Slice ix = g.Take(up, std::max<uint32_t>(a.index_count, 1) * 4);
        if (a.index_count) std::memcpy(ix.cpu, a.index_src, a.index_count * (a.index16 ? 2 : 4));
        g.Run([&](VkCommandBuffer cb) {
            g.Barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            g.Barrier(cb, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = color.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingAttachmentInfo da = ca;
            da.imageView = depth.view;
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {W, H}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            ri.pDepthAttachment = &da;
            vkCmdBeginRendering(cb, &ri);
            VkViewport vp{0, float(H), float(W), -float(H), 0, 1};
            VkRect2D rect{{0, 0}, {W, H}};
            for (bool equal : {false, true}) {
                bool ours = equal != stand_in_first;
                VkPipeline p = ours ? (equal ? stand_second : stand_first) : equal ? second[i / 2] : first[i / 2];
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                vkCmdSetViewport(cb, 0, 1, &vp);
                vkCmdSetScissor(cb, 0, 1, &rect);
                g.Bind(cb, d.binds);
                if (!ours) vkCmdBindVertexBuffers2(cb, 0, a.buffer_count, d.buffers, d.offsets, nullptr, d.strides);
                if (a.index_count) {
                    vkCmdBindIndexBuffer(cb, up.buffer, ix.offset, a.index16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                    vkCmdDrawIndexed(cb, a.index_count, 1, 0, a.base_vertex, 0);
                } else {
                    vkCmdDraw(cb, a.draw_count, 1, 0, 0);
                }
            }
            vkCmdEndRendering(cb);
            g.Barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkBufferImageCopy c{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {W, H, 1}};
            vkCmdCopyImageToBuffer(cb, color.image, VK_IMAGE_LAYOUT_GENERAL, read.buffer, 1, &c);
        });
        const float* px = reinterpret_cast<const float*>(read.cpu);
        size_t covered = 0, lost = 0;
        for (uint32_t k = 0; k < W * H; k++) covered += px[k] != 0, lost += px[k] == 1;
        gr.states++;
        gr.samples += covered;
        gr.drawn += covered;
        gr.positions_off += lost;
        if (lost && gr.shown < show) {
            gr.shown++;
            printf("  %s state %zu, %s first: %zu of %zu pixels fail EQUAL\n", name, i / 2, stand_in_first ? "stand-in" : "specialised", lost,
                   covered);
        }
    }
    bool wrong = gr.positions_off;
    Finish(std::move(gr), wrong);
}

// ---------------------------------------------------------------- pixel scenes

constexpr uint32_t kCell = 16, kCells = 32, kAtlas = kCell * kCells;

struct SampleVertex {
    float pos[4], d0[4], d1[4], b0[4], b1[4], tc[4][4], fog[4], e[4];
};

struct PixelScene {
    std::unique_ptr<State> s;
    PixelKey pk;
    DrawConstants dc{};
    SampleVertex v[4];
    bool compare_less = false;
    bool nearest = false;  // no filter weights, which round either way where two shaders' coordinates differ in the last bit
};

Image textures2d[4], textures3d[4], cubes[4], depths[4], dummy;
VkSampler linear, compare_less, compare_greater, nearest, nearest_less, nearest_greater;

void MakeTextures() {
    Buffer up = g.MakeBuffer(16 << 20);
    constexpr VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    struct Load {
        VkImage image;
        VkImageAspectFlags aspect;
        VkBufferImageCopy c;
    };
    std::vector<Load> loads;
    std::vector<std::pair<VkImage, VkImageAspectFlags>> all;
    auto fill = [&](Image& im, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t faces, bool z) {
        VkImageAspectFlags aspect = z ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        all.push_back({im.image, aspect});
        for (uint32_t f = 0; f < faces; f++)
            for (uint32_t l = 0; l < levels; l++) {
                uint32_t lw = std::max(1u, w >> l), lh = std::max(1u, h >> l), ld = std::max(1u, d >> l);
                Slice s = g.Take(up, lw * lh * ld * 4);
                for (uint32_t i = 0; i < lw * lh * ld; i++) {
                    uint32_t texel = rng();
                    if (Below(4) == 0) texel &= 0xFFFFFF;
                    if (z) texel = ToBits(Uniform(0, 1));
                    std::memcpy(s.cpu + i * 4, &texel, 4);
                }
                loads.push_back({im.image, aspect, {s.offset, 0, 0, {aspect, l, f, 1}, {}, {lw, lh, ld}}});
            }
    };
    for (int i = 0; i < 4; i++) {
        fill(textures2d[i] = g.MakeImage(VK_FORMAT_R8G8B8A8_UNORM, 16, 16, use, 1, 5), 16, 16, 1, 5, 1, false);
        fill(textures3d[i] = g.MakeImage(VK_FORMAT_R8G8B8A8_UNORM, 8, 8, use, 8, 1), 8, 8, 8, 1, 1, false);
        fill(cubes[i] = g.MakeImage(VK_FORMAT_R8G8B8A8_UNORM, 8, 8, use, 1, 1, true), 8, 8, 1, 1, 6, false);
        fill(depths[i] = g.MakeImage(VK_FORMAT_D32_SFLOAT, 16, 16, use), 16, 16, 1, 1, 1, true);
    }
    dummy = g.MakeImage(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, use);
    all.push_back({dummy.image, VK_IMAGE_ASPECT_COLOR_BIT});
    Slice zero = g.Take(up, 4);
    loads.push_back({dummy.image, VK_IMAGE_ASPECT_COLOR_BIT, {zero.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {1, 1, 1}}});
    g.Run([&](VkCommandBuffer cb) {
        for (auto& [im, aspect] : all) g.Barrier(cb, im, aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        for (auto& l : loads) vkCmdCopyBufferToImage(cb, up.buffer, l.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &l.c);
        for (auto& [im, aspect] : all)
            g.Barrier(cb, im, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    g.Free(up);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.maxLod = VK_LOD_CLAMP_NONE;
    VK(vkCreateSampler(g.device, &si, nullptr, &linear));
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.compareEnable = VK_TRUE;
    si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VK(vkCreateSampler(g.device, &si, nullptr, &compare_less));
    si.compareOp = VK_COMPARE_OP_GREATER;
    VK(vkCreateSampler(g.device, &si, nullptr, &compare_greater));
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.maxLod = 0;
    VK(vkCreateSampler(g.device, &si, nullptr, &nearest_greater));
    si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VK(vkCreateSampler(g.device, &si, nullptr, &nearest_less));
    si.compareEnable = VK_FALSE;
    VK(vkCreateSampler(g.device, &si, nullptr, &nearest));
}

std::vector<std::array<StageKind, 4>> kind_sets;
void MakeKindSets() {
    using K = StageKind;
    kind_sets = {{K::Flat, K::Flat, K::Flat, K::Flat},   {K::Volume, K::Volume, K::Volume, K::Volume},
                 {K::Cube, K::Cube, K::Cube, K::Cube},   {K::Shadow, K::Shadow, K::Shadow, K::Shadow},
                 {K::Flat, K::Flat, K::Cube, K::Cube},   {K::Flat, K::Cube, K::Flat, K::Flat},
                 {K::Flat, K::Flat, K::Flat, K::Cube},   {K::Flat, K::Shadow, K::Flat, K::Flat},
                 {K::Cube, K::Flat, K::Volume, K::Flat}, {K::Shadow, K::Flat, K::Flat, K::Volume},
                 {K::Flat, K::Flat, K::Cube, K::Flat},   {K::Volume, K::Flat, K::Shadow, K::Cube}};
}

uint32_t CombinerInput(bool final) {
    constexpr uint32_t sources[] = {0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};
    uint32_t mapping = final ? Below(2) : Below(8);
    return sources[Below(final ? 14 : 12)] | (Chance(0.5f) ? 0x10 : 0) | mapping << 5;
}
uint32_t CombinerInputs4() {
    return CombinerInput(false) | CombinerInput(false) << 8 | CombinerInput(false) << 16 | CombinerInput(false) << 24;
}
uint32_t CombinerOutput(bool alpha) {
    constexpr uint32_t targets[] = {0, 4, 5, 8, 9, 10, 11, 12, 13}, mappings[] = {0, 8, 0x10, 0x18, 0x20, 0x30};
    uint32_t flags = mappings[Below(6)] | (Chance(0.25f) ? 4 : 0);
    if (!alpha) flags |= (Chance(0.5f) ? Below(4) : 0) | (Chance(0.5f) ? Below(4) << 6 : 0);
    return targets[Below(9)] | targets[Below(9)] << 4 | targets[Below(9)] << 8 | flags << 12;
}

struct PixelOptions {
    float quad = 0.25f, alpha_test = 0.25f, kill = 0.2f, two_sided = 0.25f;
    bool modes = false;
    bool plain = false;
    bool mixed = false;
    bool alpha_at_limit = false;
    bool fogged_coordinates = false;
};

// the combiners that titles write: products of two registers or their sum into r0 and r1, and the usual final combiners
void PlainCombiners(uint32_t* d) {
    auto input = [](uint32_t reg, bool alpha) {
        constexpr uint32_t mappings[] = {0, 0, 0, 6, 6, 1, 1, 2, 4, 5, 3, 7};
        return reg | (alpha ? 0x10u : 0) | mappings[Below(12)] << 5;
    };
    uint32_t n = 1 + Below(4);
    d[53] = n | 0x11000;
    for (uint32_t i = 0; i < n; i++) {
        constexpr uint32_t regs[] = {8, 8, 9, 4, 4, 12, 12, 13, 1, 2, 0, 5};
        uint32_t rgb = 0, alpha = 0;
        for (int k = 0; k < 4; k++) {
            uint32_t r = regs[Below(12)], a = Chance(0.8f) ? r : regs[Below(12)];
            rgb = rgb << 8 | input(r, Chance(0.2f));
            alpha = alpha << 8 | input(a, true);
        }
        constexpr uint32_t maps[] = {0, 0, 0x10, 0x10, 0x20, 8, 0x18, 0x30};
        uint32_t map = maps[Below(8)] << 12, to = 12 + Below(2), other = 25 - to;
        uint32_t kinds[] = {to << 4, to, to << 8, to << 4 | other, to << 8};
        uint32_t written = kinds[Below(5)];
        d[34 + i] = rgb, d[i] = alpha;
        d[45 + i] = Chance(0.9f) ? written | map : 0;
        d[26 + i] = Chance(0.9f) ? written | map : 0;
    }
    uint32_t v1_alpha = Chance(0.5f) ? 0x1C : 0x18;
    switch (Below(5)) {
        case 0: d[8] = 0x0F0C, d[9] = 0x05001C00 | v1_alpha << 16; break;
        case 1: d[8] = 0x0C0F, d[9] = 0x05001C00 | v1_alpha << 16; break;
        case 2: d[8] = 0x130C0300, d[9] = 0x1C00; break;
        case 3: d[8] = 0x000C, d[9] = (0x10 | (Chance(0.5f) ? 12 : 13)) << 8; break;
        default: d[8] = d[9] = 0; break;
    }
}

// the title's state for the colours in dc, which the backend fills from it
void HoldColors(State& s, DrawConstants& dc) {
    auto pack = [](const float* c) {
        auto byte = [](float f) { return uint32_t(std::lround(f * 255)); };
        return byte(c[3]) << 24 | byte(c[0]) << 16 | byte(c[1]) << 8 | byte(c[2]);
    };
    for (size_t i = 0; i < 8; i++) {
        s.simple[(kMPsConstant0 >> 2) + i] = pack(dc.pc[i * 2]);
        s.simple[(kMPsConstant1 >> 2) + i] = pack(dc.pc[i * 2 + 1]);
    }
    s.simple[kMPsFinalConstant0 >> 2] = pack(dc.pc[16]);
    s.simple[kMPsFinalConstant1 >> 2] = pack(dc.pc[17]);
    s.rs[kRsTextureFactor] = pack(dc.tfactor);
    s.rs[kRsFogColor] = pack(dc.fog_color);
    s.rs[kRsFogEnable] = 1;
    s.rs[kRsFogTableMode] = 3;
    s.rs[kRsSpecularEnable] = dc.misc[3] != 0;
    DrawConstants filled{};
    FillCombinerConstants(s, filled);
    if (std::memcmp(filled.pc, dc.pc, sizeof(dc.pc)) || std::memcmp(filled.tfactor, dc.tfactor, sizeof(dc.tfactor))) {
        fprintf(stderr, "the state does not give the scene's colours\n");
        exit(2);
    }
}

void MixedCombiners(uint32_t* d) {
    auto input = [](bool alpha) {
        constexpr uint32_t registers[] = {0, 1, 2, 4, 5, 8, 8, 9, 12, 12}, maps[] = {0, 0, 0, 1, 6};
        return registers[Below(10)] | (alpha ? 0x10 : 0) | maps[Below(5)] << 5;
    };
    auto four = [&](bool alpha) { return input(alpha) << 24 | input(alpha) << 16 | input(alpha) << 8 | input(alpha); };
    uint32_t n = 1 + Below(3);
    d[53] = n | (Chance(0.5f) ? 0x1000 : 0) | (Chance(0.5f) ? 0x10000 : 0);
    d[8] = d[9] = 0;
    for (uint32_t i = 0; i < n; i++) {
        d[i] = four(true);
        d[34 + i] = four(false);
        d[26 + i] = d[45 + i] = 12 << 8;
    }
}

constexpr uint32_t kOneMinus = 1 << 5, kOfAlpha = 0x10;
constexpr uint32_t kInZero = 0, kInC0 = 1, kInFog = 3, kInV0 = 4, kInT0 = 8, kInR0 = 12;
constexpr uint32_t kInOne = kInZero | kOneMinus;
constexpr uint32_t kSumToR0 = kInR0 << 8, kMinusHalf = 8 << 12;

uint32_t FourInputs(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t flags = 0) {
    return (a | flags) << 24 | (b | flags) << 16 | (c | flags) << 8 | d | flags;
}

void OneStage(uint32_t* d, uint32_t rgb, uint32_t alpha, uint32_t output, uint32_t final_abcd, uint32_t final_efg) {
    d[53] = 1;
    d[34] = rgb, d[0] = alpha;
    d[45] = d[26] = output;
    d[8] = final_abcd, d[9] = final_efg;
}

// alpha is v0 * c0 + (1 - v0) * c0 - 0.5: c0 in 255ths less 127.5, half way between two steps of the alpha test
void AlphaAtLimitCombiner(uint32_t* d) {
    OneStage(d, FourInputs(kInV0, kInC0, kInV0 | kOneMinus, kInC0), FourInputs(kInV0, kInC0, kInV0 | kOneMinus, kInC0, kOfAlpha),
             kSumToR0 | kMinusHalf, 0, 0);
}

// the final combiner fades the coordinates of stage 0 into the fog colour
void FoggedCoordinatesCombiner(uint32_t* d) {
    OneStage(d, FourInputs(kInV0, kInOne, kInZero, kInZero), FourInputs(kInV0, kInOne, kInZero, kInZero, kOfAlpha), kSumToR0,
             FourInputs(kInFog | kOfAlpha, kInT0, kInFog, kInZero), (kInR0 | kOfAlpha) << 8);
}

std::unique_ptr<PixelScene> FuzzPixel(bool programmable, const PixelOptions& o) {
    auto ps = std::make_unique<PixelScene>();
    auto s = std::make_unique<State>();
    const auto& kinds = kind_sets[Below(uint32_t(kind_sets.size()))];
    auto k255 = [] { return float(Below(256)) / 255; };
    DrawConstants& dc = ps->dc;
    TexInfo tex[4];
    for (int i = 0; i < 4; i++) {
        TexInfo& t = tex[i];
        switch (kinds[size_t(i)]) {
            case StageKind::Flat: t.kind = Chance(0.85f) ? kTex2D : kTexNone; break;
            case StageKind::Volume: t.kind = kTex3D; break;
            case StageKind::Cube: t.kind = kTexCube; break;
            case StageKind::Shadow: t.kind = kTex2D, t.shadow = uint8_t(1 + Below(2)); break;
        }
        if (t.kind == kTex2D) {
            t.rect = Chance(0.3f);
            if (Chance(0.4f)) t.flags |= kTexTarget;
            if (!t.shadow && Chance(0.25f) && !o.plain) t.flags |= kTexWide;
        }
    }
    s->simple[kMAlphaTestEnable >> 2] = Chance(o.alpha_test);
    s->rs[kRsTwoSidedLighting] = Chance(o.two_sided);
    for (auto& t : s->tss) t[kTssAlphaKill] = Chance(o.kill) ? 4 : 0;
    for (;;) {
        if (programmable) {
            auto def = std::make_shared<PixelShader>();
            uint32_t* d = def->def;
            constexpr uint32_t counts[] = {1, 1, 2, 2, 3, 4, 6, 8};
            uint32_t n = counts[Below(8)];
            d[53] = n | (Chance(0.5f) ? 0x100 : 0) | (Chance(0.5f) ? 0x1000 : 0) | (Chance(0.5f) ? 0x10000 : 0);
            for (uint32_t i = 0; i < n; i++) {
                d[i] = CombinerInputs4();
                d[26 + i] = CombinerOutput(true);
                d[34 + i] = CombinerInputs4();
                d[45 + i] = CombinerOutput(false);
            }
            if (Chance(0.6f)) {
                auto early = [] { return CombinerInput(false) & 0x3F; };
                d[8] = CombinerInput(true) | CombinerInput(true) << 8 | CombinerInput(true) << 16 | CombinerInput(true) << 24;
                constexpr uint32_t flags[] = {0, 0x20, 0x40, 0x80, 0xE0};
                d[9] = early() << 24 | early() << 16 | early() << 8 | flags[Below(5)];
                if (Chance(0.3f)) d[9] = (d[9] & 0xF0FFFFFF) | 14u << 24;
            }
            uint32_t modes = 0;
            for (uint32_t i = 0; i < 4; i++) {
                constexpr uint32_t first[] = {0, 1, 2, 3, 4, 5}, second[] = {1, 2, 3, 4, 5, 6, 7, 0xF, 0x10, 0x11, 0x11, 0x11, 0xA};
                constexpr uint32_t third[] = {1, 4, 5, 6, 7, 9, 9, 0xB, 0xB, 0xF, 0x10, 0x11, 0x11, 0xA, 0xC, 0x1F};
                constexpr uint32_t fourth[] = {1, 4, 6, 7, 9, 9, 0xC, 0xC, 0xC, 0xD, 0xE, 0xF, 0x10, 0x11, 0xB};
                uint32_t m = o.modes ? (i == 0 ? first[Below(6)] : i == 1 ? second[Below(13)] : i == 2 ? third[Below(16)] : fourth[Below(15)])
                                     : Below(5);
                bool shadow_mode = m <= 5 || m == 0xA || m == 0x11 || m == 0x1F;
                if (tex[i].shadow && !shadow_mode) m = 2;
                modes |= m << (i * 5);
            }
            if (o.plain) {
                if (o.mixed) MixedCombiners(d);
                else PlainCombiners(d);
                modes = Below(4) == 0 ? 0 : Chance(0.5f) ? 1 : 0x21;
            }
            if (o.alpha_at_limit) AlphaAtLimitCombiner(d), modes = 0;
            if (o.fogged_coordinates) FoggedCoordinatesCombiner(d), modes = 4;
            s->rs[kRsPsTextureModes] = modes;
            d[55] = Below(4) | Below(4) << 4 | Below(5) << 8;
            d[56] = Below(3) << 16 | Below(4) << 20;
            d[42] = rng();
            s->ps = def;
        } else {
            for (int i = 0; i < 4; i++) {
                auto& t = s->tss[size_t(i)];
                constexpr uint32_t ops[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 22, 23, 24, 25};
                auto arg = [] { return Below(6) | (Chance(0.2f) ? 0x10 : 0) | (Chance(0.2f) ? 0x20 : 0); };
                t[kTssColorOp] = i && Chance(0.2f) ? 1 : ops[Below(23)];
                if (o.plain && i == 2) t[kTssColorOp] = 1;
                t[kTssAlphaOp] = Chance(0.1f) ? 1 : ops[Below(23)];
                for (uint32_t a : {kTssColorArg0, kTssColorArg1, kTssColorArg2, kTssAlphaArg0, kTssAlphaArg1, kTssAlphaArg2}) t[a] = arg();
                t[kTssResultArg] = i < 3 && Chance(0.2f) ? 5 : 1;
                t[kTssTextureTransformFlags] = Chance(0.5f) ? 0x100 : 0;
            }
        }
        ps->pk = MakePixelKey(*s, tex);
        ps->pk.quad = Chance(o.quad);
        auto out = std::make_unique<StandInConstants>();
        Scene tri;
        tri.a.topology = Topology::Triangles;
        tri.a.pretransformed = true;
        if (o.plain && MakeStandInPixelKey(ps->pk).any) continue;
        if (FillStandIn(*s, tri.a, tri.sh, ps->pk, {}, *out)) break;
    }
    dc.surf[0] = dc.surf[1] = 16;
    for (auto& c : dc.pc)
        for (float& f : c) f = k255();
    for (float& f : dc.tfactor) f = k255();
    for (float& f : dc.fog_color) f = k255();
    dc.misc[0] = float(Below(256));
    dc.misc[1] = float(Below(8));
    dc.misc[3] = Chance(0.8f);
    bool fog_off = o.plain && Chance(0.25f);
    if (o.plain) {
        for (auto& c : dc.pc)
            if (Chance(o.mixed ? 0.8f : 0.3f)) c[0] = c[1] = c[2] = c[3] = float(Below(2));
        if (Chance(0.3f)) dc.tfactor[3] = float(Below(2));
        if (o.mixed && Chance(0.8f)) dc.tfactor[0] = dc.tfactor[1] = dc.tfactor[2] = float(Below(2));
    }
    if (o.alpha_at_limit) {
        uint32_t c0 = 128 + Below(128);
        dc.pc[0][3] = float(c0) / 255;
        dc.misc[0] = float(c0 - 128 + Below(2));
    }
    HoldColors(*s, dc);
    if (fog_off) s->rs[kRsFogEnable] = 0;
    for (int i = 0; i < 4; i++) {
        dc.texsize[i][0] = dc.texsize[i][1] = 16;
        dc.texsize[i][2] = Chance(0.5f) ? 0 : 0.03f;
        dc.rtshift[i] = Chance(0.5f) ? -0.5f : 0;
        dc.rtsides[i] = Chance(0.5f) ? 0.25f : 0;
        for (float& f : dc.bump[i]) f = Uniform(-0.5f, 0.5f);
        dc.bumpl[i][0] = Uniform(0, 1), dc.bumpl[i][1] = Uniform(0, 0.5f);
        dc.spread[i][0] = 0.03f, dc.spread[i][1] = 0.02f, dc.spread[i][2] = float(1 + Below(3));
    }
    bool flip = Chance(0.5f);
    float plane[4][4], slope[4][4][2];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 4; c++) {
            plane[t][c] = c == 3 ? Uniform(0.8f, 1.5f) : Uniform(-1, 1);
            for (float& f : slope[t][c]) f = c == 3 ? Uniform(-0.2f, 0.2f) : Uniform(-1, 1);
        }
    for (int i = 0; i < 4; i++) {
        SampleVertex& v = ps->v[i];
        float x = i & 1 ? 1.0f : -1.0f, y = i & 2 ? 1.0f : -1.0f, w = Uniform(1, 1.5f);
        float p[4] = {flip ? -x * w : x * w, y * w, 0.5f * w, w};
        std::memcpy(v.pos, p, 16);
        for (float* c : {v.d0, v.d1, v.b0, v.b1})
            for (int j = 0; j < 4; j++) c[j] = k255();
        for (int t = 0; t < 4; t++)
            for (int c = 0; c < 4; c++) v.tc[t][c] = plane[t][c] + slope[t][c][0] * x + slope[t][c][1] * y;
        v.fog[0] = Uniform(-0.2f, 1.2f);
        if (fog_off) v.fog[0] = 1;
        float px = p[0] / w * 8 + 8, py = 8 - p[1] / w * 8;
        float e[4] = {px > 8 ? px - 0.5f : px, py > 8 ? py - 0.5f : py, px, py};
        std::memcpy(v.e, e, 16);
    }
    ps->compare_less = Chance(0.5f);
    ps->s = std::move(s);
    ps->nearest = o.plain;
    return ps;
}

// a pixel state in the format of tests/shader_oracle, with colours and vertices of the test's own
std::unique_ptr<PixelScene> PixelState(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string line, name, token;
    std::map<std::string, std::vector<uint32_t>> words;
    while (std::getline(in, line)) {
        std::istringstream t(line);
        t >> name;
        if (name == "kind") {
            t >> token;
            if (token != "pixel") return nullptr;
            continue;
        }
        while (t >> token) words[name].push_back(uint32_t(std::stoul(token, nullptr, 16)));
    }
    auto list = [&](const char* of, size_t n) {
        if (words[of].size() != n) {
            fprintf(stderr, "%s: the line %s does not hold %zu words\n", path.c_str(), of, n);
            exit(2);
        }
        return words[of].data();
    };
    auto ps = FuzzPixel(true, {0, 0, 0, 0});
    ps->nearest = true;
    PixelKey& k = ps->pk;
    k = {};
    k.programmable = *list("programmable", 1);
    k.count = *list("count", 1);
    std::copy_n(list("rgb_in", 8), 8, k.rgb_in);
    std::copy_n(list("a_in", 8), 8, k.a_in);
    std::copy_n(list("rgb_out", 8), 8, k.rgb_out);
    std::copy_n(list("a_out", 8), 8, k.a_out);
    k.final_abcd = list("final", 2)[0];
    k.final_efg = list("final", 2)[1];
    k.tex_modes = *list("texture_modes", 1);
    k.dot_mapping = *list("dot_mapping", 1);
    k.input_texture = *list("input_texture", 1);
    k.compare_mode = *list("compare_mode", 1);
    const uint32_t* t = list("textures", 16);
    for (size_t i = 0; i < 4; i++)
        k.tex[i] = {uint8_t(t[i * 4]), uint8_t(t[i * 4 + 1]), uint8_t(t[i * 4 + 2]), uint8_t(t[i * 4 + 3])};
    std::copy_n(list("fixed", 36), 36, &k.ff[0][0]);
    const uint32_t* f = list("flags", 6);
    k.alphakill = f[0], k.flat = f[1], k.two_sided = f[2], k.proj = f[3], k.quad = f[4], k.alphatest = f[5];
    return ps;
}

const char* kSampleVertexMain = R"(
cbuffer Sample : register(b3) { float4 v[44]; };
VOut main(uint id : SV_VertexID) {
    VOut o;
    uint at = id * 11;
    o.pos = v[at];
    o.d0 = v[at + 1];
    o.d1 = v[at + 2];
    o.b0 = v[at + 3];
    o.b1 = v[at + 4];
    o.tc0 = v[at + 5];
    o.tc1 = v[at + 6];
    o.tc2 = v[at + 7];
    o.tc3 = v[at + 8];
    o.fogamt = v[at + 9].x;
    o.e = v[at + 10];
    return o;
}
)";

std::map<StandInPixelKey, VkPipeline> stand_in_pixels;
VkShaderModule sample_vs;

void RunPixelGroup(const char* name, std::vector<std::unique_ptr<PixelScene>> scenes, KnownDifference known = {}) {
    Group gr{name, known};
    if (scenes.size() > kCells * kCells) {
        fprintf(stderr, "%s: %zu states, the target has room for %u\n", name, scenes.size(), kCells * kCells);
        exit(2);
    }
    if (!sample_vs) sample_vs = CompileModule(QuadHlsl(SharedHlsl().common + kSampleVertexMain), "vs_6_0");
    auto make = [&](VkShaderModule ps) {
        PipelineDesc d;
        d.vs = sample_vs, d.ps = ps;
        d.color = VK_FORMAT_R32G32B32A32_SFLOAT;
        d.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        return g.MakePipeline(d);
    };
    std::vector<StandInPixelKey> missing;
    for (auto& sc : scenes) {
        auto k = MakeStandInPixelKey(sc->pk);
        if (!stand_in_pixels.count(k)) stand_in_pixels[k] = VK_NULL_HANDLE, missing.push_back(k);
    }
    std::mutex lock;
    Parallel(missing.size(), [&](size_t i) {
        VkShaderModule m = CompileModule(StandInPixelHlsl(missing[i]), "ps_6_0");
        if (!m) exit(2);
        VkPipeline p = make(m);
        std::lock_guard l(lock);
        stand_in_pixels[missing[i]] = p;
    });
    std::vector<VkPipeline> pipelines(scenes.size());
    Parallel(scenes.size(), [&](size_t i) {
        VkShaderModule m = CompileModule(PixelHlsl(scenes[i]->pk), "ps_6_0");
        if (!m) return;
        pipelines[i] = make(m);
        vkDestroyShaderModule(g.device, m, nullptr);
    });
    constexpr VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    static Image target[2] = {g.MakeImage(VK_FORMAT_R32G32B32A32_SFLOAT, kAtlas, kAtlas, use),
                              g.MakeImage(VK_FORMAT_R32G32B32A32_SFLOAT, kAtlas, kAtlas, use)};
    Buffer read[2] = {g.MakeBuffer(kAtlas * kAtlas * 16), g.MakeBuffer(kAtlas * kAtlas * 16)};
    Buffer up = g.MakeBuffer((scenes.size() + 1) * 16384);
    g.Run([&](VkCommandBuffer cb) {
        for (int t = 0; t < 2; t++) {
            g.Barrier(cb, target[t].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = target[t].view;
            ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            for (float& f : ca.clearValue.color.float32) f = -2;
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {kAtlas, kAtlas}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            vkCmdBeginRendering(cb, &ri);
            for (size_t i = 0; i < scenes.size(); i++) {
                PixelScene& sc = *scenes[i];
                if (!pipelines[i]) continue;
                auto kinds = MakeStandInPixelKey(sc.pk);
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, t ? stand_in_pixels[kinds] : pipelines[i]);
                VkRect2D rect{{int32_t(i % kCells * kCell), int32_t(i / kCells * kCell)}, {kCell, kCell}};
                VkViewport vp{float(rect.offset.x), float(rect.offset.y + int(kCell)), float(kCell), -float(kCell), 0, 1};
                vkCmdSetViewport(cb, 0, 1, &vp);
                vkCmdSetScissor(cb, 0, 1, &rect);
                Binds b;
                Slice dc = g.Take(up, sizeof(sc.dc)), si = g.Take(up, sizeof(StandInConstants)), v = g.Take(up, sizeof(sc.v));
                std::memcpy(dc.cpu, &sc.dc, sizeof(sc.dc));
                std::memcpy(v.cpu, sc.v, sizeof(sc.v));
                Assembled a;
                a.pretransformed = true;
                auto out = std::make_unique<StandInConstants>();
                if (!FillStandIn(*sc.s, a, {}, sc.pk, {}, *out)) failures++;
                std::memcpy(si.cpu, out.get(), sizeof(*out));
                b.ubo[1] = {up.buffer, dc.offset, sizeof(sc.dc)};
                b.ubo[2] = {up.buffer, si.offset, sizeof(StandInConstants)};
                b.ubo[3] = {up.buffer, v.offset, sizeof(sc.v)};
                for (size_t k = 0; k < 4; k++) {
                    const TexInfo& x = sc.pk.tex[k];
                    b.views[k] = x.shadow ? depths[k].view : x.kind == kTex3D ? textures3d[k].view : x.kind == kTexCube ? cubes[k].view
                                 : x.kind == kTex2D ? textures2d[k].view : dummy.view;
                    VkSampler less = sc.nearest ? nearest_less : compare_less, greater = sc.nearest ? nearest_greater : compare_greater;
                    b.samplers[k] = x.shadow ? (sc.compare_less ? less : greater) : sc.nearest ? nearest : linear;
                }
                g.Bind(cb, b);
                vkCmdDraw(cb, 4, 1, 0, 0);
            }
            vkCmdEndRendering(cb);
            g.Barrier(cb, target[t].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkBufferImageCopy c{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {kAtlas, kAtlas, 1}};
            vkCmdCopyImageToBuffer(cb, target[t].image, VK_IMAGE_LAYOUT_GENERAL, read[t].buffer, 1, &c);
        }
    });
    std::vector<bool> low_bit_mux;
    for (auto& sc : scenes) low_bit_mux.push_back(PixelHlsl(sc->pk).find("uint(r0.a * 255) & 1") != std::string::npos);
    auto save = [&](size_t i) { Save(std::string(name) + " " + std::to_string(i), PixelHlsl(scenes[i]->pk)); };
    for (size_t i = 0; i < scenes.size(); i++) {
        if (!pipelines[i]) continue;
        gr.states++;
        gr.mux_states += low_bit_mux[i];
        for (uint32_t k = 0; k < kCell * kCell; k++) {
            size_t x = i % kCells * kCell + k % kCell, y = i / kCells * kCell + k / kCell;
            const float* r = reinterpret_cast<const float*>(read[0].cpu) + (y * kAtlas + x) * 4;
            const float* o = reinterpret_cast<const float*>(read[1].cpu) + (y * kAtlas + x) * 4;
            gr.samples++;
            gr.drawn += r[0] != -2 || o[0] != -2;
            bool killed_off = (r[0] == -2) != (o[0] == -2);
            if (killed_off && known.excuses == Excuses::Discards) {
                gr.known_off++;
                continue;
            }
            gr.positions_off += killed_off;
            if (killed_off) {
                if (gr.shown++ < show) {
                    save(i);
                    printf("  %s state %zu pixel %u: discarded by the %s alone\n", name, i, k, r[0] == -2 ? "specialised" : "stand-in");
                }
                continue;
            }
            for (int c = 0; c < 4; c++) {
                double d = Difference(o[c], r[c]);
                if (d == 0) continue;
                if (d > 1e-5 && c < 3 && o[c] < r[c] && known.excuses == Excuses::LowerRgb) {
                    gr.known_off++;
                    continue;
                }
                gr.values_off++;
                if (d > 1e-5 && low_bit_mux[i]) {
                    gr.mux_off++;
                    continue;
                }
                gr.states_off += d > 1e-5;
                if (d == INFINITY) gr.unlike++;
                else if (d > gr.worst) gr.worst = d, gr.worst_label = "state " + std::to_string(i);
                if (d > 1e-5 && gr.shown++ < show) {
                    save(i);
                    printf("  %s state %zu pixel %u.%d: stand-in %.7g specialised %.7g, modes %05X kinds %d%d%d%d%s\n", name, i, k, c, o[c], r[c],
                           scenes[i]->pk.tex_modes, int(MakeStandInPixelKey(scenes[i]->pk).kinds[0]), int(MakeStandInPixelKey(scenes[i]->pk).kinds[1]),
                           int(MakeStandInPixelKey(scenes[i]->pk).kinds[2]), int(MakeStandInPixelKey(scenes[i]->pk).kinds[3]), scenes[i]->pk.quad ? " quad" : "");
                }
            }
        }
    }
    g.Free(up);
    g.Free(read[0]);
    g.Free(read[1]);
    for (VkPipeline p : pipelines) vkDestroyPipeline(g.device, p, nullptr);
    // a filter weight or the alpha test may round the other way in a few pixels
    bool wrong = gr.worst > 2e-3 || gr.unlike || gr.positions_off > 3 || gr.states_off > 12;
    Finish(std::move(gr), wrong);
}

struct ClampCase {
    const char* name;
    uint32_t clamped_stage_bits;
    std::vector<Ins> program;
    uint32_t fvf = 0;
    float far_edge = 0.9995f;
    uint32_t stage1_state = 0;
    uint32_t stage1_value = 0;
    uint32_t address = kTaddressWrap;
};

void ClampScene(const ClampCase& c, Scene& sc) {
    constexpr uint32_t kVertices = 4;
    State& s = sc.s;
    for (auto& t : s.tss) t[kTssAddressU] = t[kTssAddressV] = c.address;
    if (c.stage1_state) s.tss[1][c.stage1_state] = c.stage1_value;
    auto corner = [&](uint32_t v, uint8_t* at) {
        float uv[2] = {v & 1 ? c.far_edge : 0.0005f, v & 2 ? c.far_edge : 0.0005f};
        std::memcpy(at, uv, sizeof(uv));
    };
    if (c.fvf) {
        VertexShader layout;
        FvfInputs(c.fvf, layout);
        uint32_t stride = layout.stream_stride[0];
        uint8_t* data = AddStream(s, 0, stride, kVertices);
        for (uint32_t v = 0; v < kVertices; v++) corner(v, data + v * stride + layout.inputs[9].offset);
        s.vs_handle = c.fvf;
    } else {
        s.vs = std::make_shared<VertexShader>();
        for (const Ins& i : c.program) Emit(s.vs->program, i);
        auto type = [](uint32_t r) { return r == 0 ? 0x32u : r == 9 ? 0x22u : 0x42u; };
        Declare(sc, 1 | 1 << 9 | 1 << 10, type, kVertices, [&](uint32_t r, uint32_t v, uint8_t* at) {
            if (r == 9) return corner(v, at);
            float f[4] = {v & 1 ? 3.0f : 0, v & 2 ? 3.0f : 0, 0, 1};
            std::memcpy(at, f, TypeSize(type(r)));
        });
    }
    Classify(sc, kVertices);
    if (sc.sh.prog) PrepareProgram(s);
}

void RunClampGroup(const char* name) {
    constexpr uint32_t kT0 = 9, kT1 = 10, kXy = 12;
    auto copy = [](uint32_t out, uint32_t input, uint32_t last) {
        return Ins{.mac = 1, .input = input, .a = In(), .out_mask = kXy, .out = out, .last = last};
    };
    auto row = [](uint32_t constant, uint32_t lane) {
        return Ins{.mac = 7, .constant = constant, .input = 9, .a = In(), .b = Const(), .mac_mask = lane, .temp = 9};
    };
    Ins scrolled{.mac = 1, .a = Temp(9, 0x15), .out_mask = kXy, .out = kT1, .last = 1};
    constexpr uint32_t kPretransformed = 0x104, kTransformed = 0x102;
    const ClampCase cases[] = {
        {"the limousine's tub: a still layer and a scrolled one", 1, {row(141, 8), row(142, 4), copy(kT0, 9, 0), scrolled}},
        {"a sprite", 1, {copy(kT0, 9, 1)}},
        {"one set of coordinates for two stages", 3, {copy(kT0, 9, 0), copy(kT1, 9, 1)}},
        {"a vertex program, where a texture matrix does nothing", 3, {copy(kT0, 9, 0), copy(kT1, 9, 1)}, 0, 0.9995f, kTssTextureTransformFlags, 2},
        {"stage 1 copies coordinates past 1 from another register", 1, {copy(kT0, 9, 0), copy(kT1, 10, 1)}},
        {"a texture that repeats", 0, {copy(kT0, 9, 1)}, 0, 1.5f},
        {"no stage wraps", 0, {copy(kT0, 9, 1)}, 0, 0.9995f, 0, 0, kTaddressClamp},
        {"fixed function", 15, {}, kTransformed},
        {"fixed function with a texture matrix", 13, {}, kTransformed, 0.9995f, kTssTextureTransformFlags, 2},
        {"fixed function with texgen", 13, {}, kTransformed, 0.9995f, kTssTexCoordIndex, 1 << 16},
        {"pretransformed, where a texture matrix does nothing", 15, {}, kPretransformed, 0.9995f, kTssTextureTransformFlags, 2},
    };
    Group gr{name};
    for (const ClampCase& c : cases) {
        Scene sc;
        ClampScene(c, sc);
        uint32_t got = ClampedStages(sc.s, sc.a);
        gr.states++, gr.samples++, gr.drawn++;
        if (got == c.clamped_stage_bits) continue;
        gr.states_off++;
        printf("  %s, %s: clamps stages %X, want %X\n", name, c.name, got, c.clamped_stage_bits);
    }
    bool wrong = gr.states_off;
    Finish(std::move(gr), wrong);
}

template <typename F>
auto Many(size_t n, F make) {
    std::vector<decltype(make())> v;
    for (size_t i = 0; i < n; i++) v.push_back(make());
    return v;
}

}  // namespace

int main(int argc, char** argv) {
    uint32_t seed = 1;
    std::string only, cases, dumps;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string option = argv[i], value = argv[i + 1];
        if (option == "--seed") seed = uint32_t(std::stoul(value));
        else if (option == "--show") show = std::stoi(value);
        else if (option == "--only") only = value;
        else if (option == "--cases") cases = value;
        else if (option == "--dumps") dumps = value;
        else {
            fprintf(stderr, "unknown option %s\n", option.c_str());
            return 2;
        }
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (only.empty() || only == "converted vertex mapping") {
        State state{};
        auto shader = std::make_shared<VertexShader>();
        shader->inputs[0] = {0, 2, 0x12};
        state.vs = shader;
        state.vs_handle = 0x1001;
        state.streams[0] = {0x1000, 4};
        Assembled assembled;
        kernel::W32(0x1004, (64u << 20) - 8);
        if (!Assemble(state, 1, 0, 1, nullptr, assembled)) return 2;
        kernel::W32(0x1004, (64u << 20) - 4);
        if (Assemble(state, 1, 0, 1, nullptr, assembled)) return 2;
        if (!only.empty()) return 0;
    }
    g_reversed_depth = true;
    g.Open();
    auto wanted = [&](const char* name) {
        rng.seed(seed);
        guest_used = 0x1000;
        return std::string(name).find(only) != std::string::npos;
    };
    auto vertices = [&](const char* name, size_t count, auto make, Differences differences = Differences::Fail) {
        if (wanted(name)) RunVertexGroup(name, Many(count, make), differences);
    };
    auto equal = [&](const char* name, size_t count, auto make) {
        if (wanted(name)) RunEqualGroup(name, Many(count, make));
    };
    auto transforms = [k = 0u]() mutable { return TransformProgram(k++ % 5); };
    auto dumped = StateFiles(dumps);

    if (wanted("vs oracle cases")) RunVertexGroup("vs oracle cases", ReadStates(StateFiles(cases), VertexState));
    vertices("vs formats", std::size(kTypes), [k = 0u]() mutable { return FormatScene(kTypes[k++]); });
    vertices("vs one lane", 16, [k = 0u]() mutable {
        uint32_t at = k++;
        return LaneScene(3 + (at & 1), at >> 2, at >> 1 & 1);
    });
    vertices("vs rcc", 1, RccScene);
    vertices("vs zero products", std::size(kZeroProducts), [k = 0u]() mutable { return ZeroProductScene(kZeroProducts[k++]); });
    auto dumped_vertices = ReadStates(dumped, VertexState);
    if (!dumped_vertices.empty() && wanted("vs dumped")) RunVertexGroup("vs dumped", std::move(dumped_vertices));
    vertices("vs transform programs", 60, transforms);
    vertices("vs program fuzz", 200, [] { return FuzzProgram(false); }, Differences::AreJudged);
    vertices("vs program fuzz wild", 200, [] { return FuzzProgram(true); }, Differences::AreJudged);
    vertices("vs program fuzz written", 200, [] { return FuzzProgram(true, true); }, Differences::AreJudged);
    vertices("vs fixed transform", 200, [] { return FixedTransformScene(); });
    vertices("vs fixed quads", 8, [] { return FixedQuadScene(); });
    vertices("vs pretransformed", 60, [] { return PretransformedScene(); });
    equal("equal programs", 40, transforms);
    equal("equal fixed", 30, [] { return FixedTransformScene(); });
    equal("equal pretransformed", 20, [] { return PretransformedScene(); });

    if (wanted("clamped stages")) RunClampGroup("clamped stages");

    MakeKindSets();
    rng.seed(seed);
    MakeTextures();
    auto pixels = [&](const char* name, size_t count, bool programmable, PixelOptions o, KnownDifference known = {}) {
        if (wanted(name)) RunPixelGroup(name, Many(count, [&] { return FuzzPixel(programmable, o); }), known);
    };
    pixels("ps combiners", 300, true, {0, 0, 0, 0});
    pixels("ps texture modes", 300, true, {0, 0, 0, 0, true});
    pixels("ps fixed stages", 300, false, {0, 0, 0, 0});
    auto dumped_pixels = ReadStates(dumped, PixelState);
    if (!dumped_pixels.empty() && wanted("ps dumped")) RunPixelGroup("ps dumped", std::move(dumped_pixels));
    pixels("ps plain combiners", 400, true, {.quad = 0.2f, .alpha_test = 0.2f, .kill = 0.2f, .two_sided = 0, .plain = true});
    pixels("ps plain fixed", 300, false, {.quad = 0.2f, .alpha_test = 0.2f, .kill = 0.2f, .two_sided = 0, .plain = true});
    pixels("ps mixed combiners", 400, true, {.quad = 0.2f, .alpha_test = 0.2f, .kill = 0.2f, .two_sided = 0, .plain = true, .mixed = true});
    pixels("ps mixed fixed", 400, false, {.quad = 0.2f, .alpha_test = 0.2f, .kill = 0.2f, .two_sided = 0, .plain = true, .mixed = true});
    pixels("ps quad", 100, true, {1, 0, 0, 0});
    pixels("ps fixed quad", 60, false, {1, 0, 0, 0});
    pixels("ps alpha test", 100, true, {0, 1, 0, 0});
    pixels("ps alpha kill", 100, true, {0, 0, 0.7f, 0});
    pixels("ps fixed alpha kill", 60, false, {0, 0, 0.7f, 0});
    pixels("ps two sided", 60, true, {0, 0, 0, 1});
    pixels("ps everything", 200, true, {0.5f, 0.5f, 0.4f, 0.5f, true});
    pixels("ps alpha at limit", 100, true, {.quad = 0, .alpha_test = 1, .kill = 0, .two_sided = 0, .alpha_at_limit = true},
           {Excuses::Discards, "the stand-in rounds an alpha at the limit of the alpha test another way, #92"});
    pixels("ps fogged coordinates", 100, true, {.quad = 0, .alpha_test = 0, .kill = 0, .two_sided = 0, .fogged_coordinates = true},
           {Excuses::LowerRgb, "the stand-in clamps a coordinate over 1 before the fog, #92"});

    if (groups.empty()) {
        fprintf(stderr, "no group has \"%s\" in its name\n", only.c_str());
        return 2;
    }
    printf("\n%-24s %7s %7s %9s %12s %12s %14s  %s\n", "group", "states", "off", "samples", "not bit eq", "values off", "largest diff", "where");
    for (auto& gr : groups)
        printf("%-24s %7zu %7zu %9zu %12zu %12zu %14.3g  %s%s%s\n", gr.name, gr.states, gr.states_off, gr.samples, gr.positions_off, gr.values_off,
               gr.worst, gr.worst_label.c_str(), gr.unlike ? (" UNLIKE " + std::to_string(gr.unlike)).c_str() : "",
               gr.wrong ? " WRONG" : gr.known_off ? " KNOWN" : "");
    for (auto& gr : groups) {
        if (gr.never_ran) printf("%s: the shader never ran for %zu vertices\n", gr.name, gr.never_ran);
        else if (!gr.drawn) printf("%s: nothing was drawn, so nothing was compared\n", gr.name);
    }
    for (auto& gr : groups)
        if (std::any_of(std::begin(gr.verdicts), std::end(gr.verdicts), [](int n) { return n > 0; }))
            printf("%s, states that differ by more than 1e-5 or in a position bit, by the CPU reference: stand-in right %d, "
                   "specialised right %d, neither %d, value past 1e15 on the way %d, "
                   "position off by 1e-5 or less %d, only outputs the reference lacks %d\n", gr.name,
                   gr.verdicts[kStandInRight], gr.verdicts[kSpecialisedRight], gr.verdicts[kNeither], gr.verdicts[kNotFinite],
                   gr.verdicts[kPositionBitsOff], gr.verdicts[kAgree]);
    size_t mux_states = 0, mux_off = 0;
    for (auto& gr : groups) mux_states += gr.mux_states, mux_off += gr.mux_off;
    printf("pixel states that mux by the low bit of r0.a: %zu, channel values that picked the other input: %zu (not in the table)\n",
           mux_states, mux_off);
    for (auto& gr : groups) {
        if (gr.known.excuses == Excuses::Nothing) continue;
        if (gr.known_off)
            printf("known: %s: %zu %s (not in the table)\n", gr.known.text, gr.known_off,
                   gr.known.excuses == Excuses::Discards ? "pixels discarded by one shader alone" : "rgb values");
        else printf("note, did not occur: %s: remove it if it is fixed\n", gr.known.text);
    }
    if (compile_errors) failures++;
    printf("%s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
