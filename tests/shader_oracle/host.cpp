#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "gpu/shaders.h"
#include "gpu/vertex.h"

extern "C" {
#include "nv2a_combiner.h"
#include "nv2a_vsh_interp.h"
}

namespace {

constexpr int kPixelSamples = 48;
constexpr int kStages = 4;
constexpr int kInputRegisters = 16;
constexpr int kDiffuseRegister = 3;
constexpr int kVertexOutFloats = 37;
constexpr int kVertexConstants = 192;
constexpr int kCombinerFactors = 18;
constexpr uint32_t kInputBytes = 16;
constexpr float kTargetWidth = 640.0f;
constexpr float kTargetHeight = 480.0f;
constexpr float kDepthScale = 16777215.0f;
constexpr float kFogTableLinear = 3.0f;
constexpr float kUntouchedPixel = -1.0f;

template <typename T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (p) p->Release();
    }
    T* operator->() const { return p; }
    T** Out() {
        if (p) p->Release();
        p = nullptr;
        return &p;
    }
};

void Check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return;
    char text[160];
    snprintf(text, sizeof(text), "%s failed with %08lX", what, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
}

float FromBits(uint32_t v) {
    float f;
    std::memcpy(&f, &v, sizeof(f));
    return f;
}

uint32_t ToBits(float f) {
    uint32_t v;
    std::memcpy(&v, &f, sizeof(v));
    return v;
}

void PrintFloats(const float* v, size_t n) {
    for (size_t i = 0; i < n; i++) printf(" %08X", ToBits(v[i]));
}

struct StateInput {
    uint32_t vertex = 0;
    uint32_t reg = 0;
    uint32_t format = 0;
    std::vector<uint8_t> bytes;
};

struct StateFile {
    std::string kind;
    std::string text;
    std::map<std::string, std::vector<uint32_t>> words;
    std::vector<StateInput> inputs;

    const std::vector<uint32_t>& List(const std::string& name) const {
        auto it = words.find(name);
        if (it == words.end()) throw std::runtime_error("the state has no line " + name);
        return it->second;
    }
    const std::vector<uint32_t>& Words(const std::string& name, size_t count) const {
        const std::vector<uint32_t>& list = List(name);
        if (list.size() != count) throw std::runtime_error("the line " + name + " has the wrong length");
        return list;
    }
    uint32_t Word(const std::string& name) const { return Words(name, 1)[0]; }
};

StateFile ReadState(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read the state file");
    StateFile state;
    std::string line;
    while (std::getline(in, line)) {
        state.text += line + "\n";
        std::istringstream tokens(line);
        std::string name, token;
        if (!(tokens >> name)) continue;
        if (name == "kind") {
            tokens >> state.kind;
        } else if (name == "input") {
            StateInput input;
            tokens >> std::hex >> input.vertex >> input.reg >> input.format >> token;
            for (size_t i = 0; i + 1 < token.size(); i += 2) {
                input.bytes.push_back(static_cast<uint8_t>(std::stoul(token.substr(i, 2), nullptr, 16)));
            }
            state.inputs.push_back(std::move(input));
        } else {
            auto& words = state.words[name];
            while (tokens >> token) words.push_back(static_cast<uint32_t>(std::stoul(token, nullptr, 16)));
        }
    }
    return state;
}

struct Random {
    uint64_t state;
    explicit Random(const std::string& text, uint64_t seed) : state(1469598103934665603ull ^ seed) {
        for (unsigned char c : text) state = (state ^ c) * 1099511628211ull;
        state |= 1;
    }
    uint32_t Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state >> 32);
    }
    float Unit() { return static_cast<float>(Next() % 256) / 255.0f; }
};

Random SampleRandom(const StateFile& state, uint64_t seed) {
    Random random(state.text, seed);
    auto chosen = state.words.find("sample_seed");
    if (chosen != state.words.end() && chosen->second.size() == 2) {
        random.state = static_cast<uint64_t>(chosen->second[0]) << 32 | chosen->second[1];
    }
    printf("seed %08X %08X\n", static_cast<uint32_t>(random.state >> 32), static_cast<uint32_t>(random.state));
    return random;
}

const char* kSampleVertexShader = R"(
struct VOut {
    float4 pos : SV_Position;
    float4 d0 : COLOR0;
    float4 d1 : COLOR1;
    float4 b0 : COLOR2;
    float4 b1 : COLOR3;
    float4 tc0 : TEXCOORD0;
    float4 tc1 : TEXCOORD1;
    float4 tc2 : TEXCOORD2;
    float4 tc3 : TEXCOORD3;
    float fogamt : TEXCOORD4;
};
cbuffer Sample : register(b2) {
    float4 position;
    float4 diffuse;
    float4 specular;
    float4 coords[4];
    float4 fog;
};
VOut main(uint id : SV_VertexID) {
    VOut o;
    o.pos = position;
    o.d0 = diffuse;
    o.d1 = specular;
    o.b0 = diffuse;
    o.b1 = specular;
    o.tc0 = coords[0];
    o.tc1 = coords[1];
    o.tc2 = coords[2];
    o.tc3 = coords[3];
    o.fogamt = fog.a;
    return o;
}
)";

struct SampleConstants {
    float position[4];
    float diffuse[4];
    float specular[4];
    float coords[kStages][4];
    float fog[4];
};

struct StageTextures {
    Com<ID3D11Texture2D> flat;
    Com<ID3D11Texture2D> cube;
    Com<ID3D11Texture3D> volume;
    Com<ID3D11ShaderResourceView> flat_view;
    Com<ID3D11ShaderResourceView> cube_view;
    Com<ID3D11ShaderResourceView> volume_view;
};

struct Gpu {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Buffer> vertex_constants;
    Com<ID3D11Buffer> draw_constants;
    Com<ID3D11Buffer> sample_constants;
    Com<ID3D11SamplerState> sampler;
    Com<ID3D11Texture2D> target;
    Com<ID3D11Texture2D> target_copy;
    Com<ID3D11RenderTargetView> target_view;
    Com<ID3D11VertexShader> sample_shader;
    StageTextures stages[kStages];
};

void Compile(const std::string& source, const char* profile, Com<ID3DBlob>& code) {
    Com<ID3DBlob> messages;
    HRESULT hr = D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, code.Out(), messages.Out());
    if (SUCCEEDED(hr)) return;
    std::string text = "the HLSL does not compile";
    if (messages.p) text += ": " + std::string(static_cast<const char*>(messages->GetBufferPointer()));
    throw std::runtime_error(text);
}

void MakeBuffer(Gpu& gpu, size_t bytes, UINT bind, D3D11_USAGE usage, Com<ID3D11Buffer>& out) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>((bytes + 15) & ~size_t(15));
    desc.Usage = usage;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = usage == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ : 0;
    Check(gpu.device->CreateBuffer(&desc, nullptr, out.Out()), "CreateBuffer");
}

void MakeStageTextures(Gpu& gpu, StageTextures& stage) {
    D3D11_TEXTURE2D_DESC flat{};
    flat.Width = 1;
    flat.Height = 1;
    flat.MipLevels = 1;
    flat.ArraySize = 1;
    flat.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    flat.SampleDesc.Count = 1;
    flat.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    Check(gpu.device->CreateTexture2D(&flat, nullptr, stage.flat.Out()), "CreateTexture2D");
    Check(gpu.device->CreateShaderResourceView(stage.flat.p, nullptr, stage.flat_view.Out()), "CreateShaderResourceView");
    D3D11_TEXTURE2D_DESC cube = flat;
    cube.ArraySize = 6;
    cube.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    Check(gpu.device->CreateTexture2D(&cube, nullptr, stage.cube.Out()), "CreateTexture2D");
    Check(gpu.device->CreateShaderResourceView(stage.cube.p, nullptr, stage.cube_view.Out()), "CreateShaderResourceView");
    D3D11_TEXTURE3D_DESC volume{};
    volume.Width = 1;
    volume.Height = 1;
    volume.Depth = 1;
    volume.MipLevels = 1;
    volume.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    volume.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    Check(gpu.device->CreateTexture3D(&volume, nullptr, stage.volume.Out()), "CreateTexture3D");
    Check(gpu.device->CreateShaderResourceView(stage.volume.p, nullptr, stage.volume_view.Out()),
          "CreateShaderResourceView");
}

void MakeGpu(Gpu& gpu) {
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, gpu.device.Out(),
                            nullptr, gpu.context.Out()),
          "D3D11CreateDevice with the WARP driver");
    MakeBuffer(gpu, kVertexConstants * 16, D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, gpu.vertex_constants);
    MakeBuffer(gpu, sizeof(gpu::DrawConstants), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, gpu.draw_constants);
    MakeBuffer(gpu, sizeof(SampleConstants), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, gpu.sample_constants);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    Check(gpu.device->CreateSamplerState(&sampler, gpu.sampler.Out()), "CreateSamplerState");
    D3D11_TEXTURE2D_DESC target{};
    target.Width = kPixelSamples;
    target.Height = 1;
    target.MipLevels = 1;
    target.ArraySize = 1;
    target.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    target.SampleDesc.Count = 1;
    target.BindFlags = D3D11_BIND_RENDER_TARGET;
    Check(gpu.device->CreateTexture2D(&target, nullptr, gpu.target.Out()), "CreateTexture2D");
    Check(gpu.device->CreateRenderTargetView(gpu.target.p, nullptr, gpu.target_view.Out()), "CreateRenderTargetView");
    target.BindFlags = 0;
    target.Usage = D3D11_USAGE_STAGING;
    target.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Check(gpu.device->CreateTexture2D(&target, nullptr, gpu.target_copy.Out()), "CreateTexture2D");
    Com<ID3DBlob> code;
    Compile(kSampleVertexShader, "vs_5_0", code);
    Check(gpu.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         gpu.sample_shader.Out()),
          "CreateVertexShader");
    for (StageTextures& stage : gpu.stages) MakeStageTextures(gpu, stage);
}

gpu::PixelKey ReadPixelKey(const StateFile& state) {
    gpu::PixelKey key;
    key.programmable = state.Word("programmable");
    key.count = state.Word("count");
    const auto& rgb_in = state.Words("rgb_in", 8);
    const auto& a_in = state.Words("a_in", 8);
    const auto& rgb_out = state.Words("rgb_out", 8);
    const auto& a_out = state.Words("a_out", 8);
    for (int i = 0; i < 8; i++) {
        key.rgb_in[i] = rgb_in[i];
        key.a_in[i] = a_in[i];
        key.rgb_out[i] = rgb_out[i];
        key.a_out[i] = a_out[i];
    }
    const auto& final_inputs = state.Words("final", 2);
    key.final_abcd = final_inputs[0];
    key.final_efg = final_inputs[1];
    key.tex_modes = state.Word("texture_modes");
    key.dot_mapping = state.Word("dot_mapping");
    key.input_texture = state.Word("input_texture");
    key.compare_mode = state.Word("compare_mode");
    const auto& textures = state.Words("textures", kStages * 4);
    for (int i = 0; i < kStages; i++) {
        key.tex[i].kind = static_cast<uint8_t>(textures[i * 4]);
        key.tex[i].rect = static_cast<uint8_t>(textures[i * 4 + 1]);
    }
    const auto& fixed = state.Words("fixed", kStages * 9);
    for (int i = 0; i < kStages * 9; i++) key.ff[i / 9][i % 9] = fixed[i];
    const auto& flags = state.Words("flags", 6);
    key.flat = flags[1];
    key.two_sided = flags[2];
    key.proj = flags[3];
    return key;
}

enum class StageResult { Opaque, Coordinates, Zero, Texture };

StageResult ResultOf(uint32_t mode, uint8_t kind) {
    switch (mode) {
        case 0: return StageResult::Opaque;
        case 4: return StageResult::Coordinates;
        case 1:
        case 2:
        case 3:
        case 6:
        case 7:
        case 9:
        case 0xB:
        case 0xC:
        case 0xD:
        case 0xE:
        case 0xF:
        case 0x10: return kind == gpu::kTexNone ? StageResult::Opaque : StageResult::Texture;
        default: return StageResult::Zero;
    }
}

uint32_t PackColor(const float* c) {
    auto byte = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return byte(c[3]) << 24 | byte(c[0]) << 16 | byte(c[1]) << 8 | byte(c[2]);
}

struct PixelSample {
    SampleConstants constants;
    float fog_color[3];
    float texture[kStages][4];
    float stage_result[kStages][4];
};

constexpr uint32_t kTextureModeClipPlane = 5;

PixelSample MakePixelSample(const gpu::PixelKey& key, bool specular, int index, Random& random) {
    PixelSample sample{};
    auto value = [&] { return index == 0 ? 0.0f : index == 1 ? 1.0f : index == 2 ? 128.0f / 255.0f : random.Unit(); };
    SampleConstants& c = sample.constants;
    c.position[0] = (static_cast<float>(index) + 0.5f) / kPixelSamples * 2.0f - 1.0f;
    c.position[2] = 0.5f;
    c.position[3] = 1.0f;
    for (int i = 0; i < 4; i++) c.diffuse[i] = value();
    for (int i = 0; i < 4; i++) c.specular[i] = value();
    for (int i = 0; i < 3; i++) sample.fog_color[i] = value();
    bool final_combiner = key.final_abcd || key.final_efg;
    c.fog[3] = value();
    if (!final_combiner) c.fog[3] = 1.0f;
    if (!specular) {
        c.specular[0] = c.specular[1] = c.specular[2] = 0.0f;
        c.specular[3] = 1.0f;
    }
    for (int stage = 0; stage < kStages; stage++) {
        uint32_t mode = (key.tex_modes >> (stage * 5)) & 0x1F;
        for (int i = 0; i < 4; i++) sample.texture[stage][i] = value();
        for (int i = 0; i < 3; i++) c.coords[stage][i] = value();
        c.coords[stage][3] = 1.0f;
        if (mode == kTextureModeClipPlane) {
            for (int i = 0; i < 4; i++) c.coords[stage][i] = (key.compare_mode >> (stage * 4 + i)) & 1 ? -1.0f : 1.0f;
        }
        float* result = sample.stage_result[stage];
        switch (ResultOf(mode, key.tex[stage].kind)) {
            case StageResult::Opaque: result[3] = 1.0f; break;
            case StageResult::Coordinates: std::memcpy(result, c.coords[stage], sizeof(float) * 4); break;
            case StageResult::Texture: std::memcpy(result, sample.texture[stage], sizeof(float) * 4); break;
            case StageResult::Zero: break;
        }
    }
    return sample;
}

void UploadStageTexture(Gpu& gpu, const gpu::PixelKey& key, int stage, const float* color) {
    const StageTextures& t = gpu.stages[stage];
    switch (key.tex[stage].kind) {
        case gpu::kTex2D: gpu.context->UpdateSubresource(t.flat.p, 0, nullptr, color, 16, 16); break;
        case gpu::kTex3D: gpu.context->UpdateSubresource(t.volume.p, 0, nullptr, color, 16, 16); break;
        case gpu::kTexCube:
            for (UINT face = 0; face < 6; face++) gpu.context->UpdateSubresource(t.cube.p, face, nullptr, color, 16, 16);
            break;
        default: break;
    }
}

ID3D11ShaderResourceView* StageView(const Gpu& gpu, const gpu::PixelKey& key, int stage) {
    const StageTextures& t = gpu.stages[stage];
    switch (key.tex[stage].kind) {
        case gpu::kTex2D: return t.flat_view.p;
        case gpu::kTex3D: return t.volume_view.p;
        case gpu::kTexCube: return t.cube_view.p;
        default: return nullptr;
    }
}

Nv2aCombiner ReferenceCombiner(const gpu::PixelKey& key, const gpu::DrawConstants& constants) {
    Nv2aCombiner rc{};
    for (int i = 0; i < 8; i++) {
        rc.color_icw[i] = key.rgb_in[i];
        rc.alpha_icw[i] = key.a_in[i];
        rc.color_ocw[i] = key.rgb_out[i];
        rc.alpha_ocw[i] = key.a_out[i];
        rc.factor0[i] = PackColor(constants.pc[i * 2]);
        rc.factor1[i] = PackColor(constants.pc[i * 2 + 1]);
    }
    rc.final0 = key.final_abcd;
    rc.final1 = key.final_efg;
    rc.final_c0 = PackColor(constants.pc[16]);
    rc.final_c1 = PackColor(constants.pc[17]);
    rc.control = key.count;
    rc.stage_program = key.tex_modes;
    return rc;
}

void RunPixel(Gpu& gpu, const StateFile& state, uint64_t seed) {
    gpu::PixelKey key = ReadPixelKey(state);
    if (!key.programmable) {
        printf("skip the fixed function pixel pipeline has no combiner state\n");
        return;
    }
    Com<ID3DBlob> code;
    Compile(gpu::PixelHlsl(key), "ps_5_0", code);
    Com<ID3D11PixelShader> shader;
    Check(gpu.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.Out()),
          "CreatePixelShader");
    bool specular = state.Word("specular") != 0;
    gpu::DrawConstants constants{};
    const auto& factors = state.Words("factors", kCombinerFactors * 4);
    for (int i = 0; i < kCombinerFactors * 4; i++) constants.pc[i / 4][i % 4] = FromBits(factors[i]);
    constants.misc[3] = specular ? 1.0f : 0.0f;
    for (int stage = 0; stage < kStages; stage++) {
        constants.texsize[stage][0] = constants.texsize[stage][1] = 1.0f;
        constants.bumpl[stage][1] = 1.0f;
    }
    Nv2aCombiner rc = ReferenceCombiner(key, constants);

    ID3D11DeviceContext* context = gpu.context.p;
    const float untouched[4] = {kUntouchedPixel, kUntouchedPixel, kUntouchedPixel, kUntouchedPixel};
    context->ClearRenderTargetView(gpu.target_view.p, untouched);
    context->OMSetRenderTargets(1, &gpu.target_view.p, nullptr);
    D3D11_VIEWPORT viewport = {0, 0, kPixelSamples, 1, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    context->VSSetShader(gpu.sample_shader.p, nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(shader.p, nullptr, 0);
    ID3D11Buffer* sample_buffers[3] = {nullptr, nullptr, gpu.sample_constants.p};
    context->VSSetConstantBuffers(0, 3, sample_buffers);
    ID3D11Buffer* draw_buffers[2] = {gpu.vertex_constants.p, gpu.draw_constants.p};
    context->PSSetConstantBuffers(0, 2, draw_buffers);
    ID3D11SamplerState* samplers[kStages] = {gpu.sampler.p, gpu.sampler.p, gpu.sampler.p, gpu.sampler.p};
    context->PSSetSamplers(0, kStages, samplers);
    ID3D11ShaderResourceView* views[kStages];
    for (int stage = 0; stage < kStages; stage++) views[stage] = StageView(gpu, key, stage);
    context->PSSetShaderResources(0, kStages, views);

    Random random = SampleRandom(state, seed);
    std::vector<PixelSample> samples;
    for (int index = 0; index < kPixelSamples; index++) {
        samples.push_back(MakePixelSample(key, specular, index, random));
        const PixelSample& sample = samples.back();
        std::memcpy(constants.fog_color, sample.fog_color, sizeof(sample.fog_color));
        context->UpdateSubresource(gpu.draw_constants.p, 0, nullptr, &constants, 0, 0);
        context->UpdateSubresource(gpu.sample_constants.p, 0, nullptr, &sample.constants, 0, 0);
        for (int stage = 0; stage < kStages; stage++) UploadStageTexture(gpu, key, stage, sample.texture[stage]);
        context->Draw(1, 0);
    }
    context->CopyResource(gpu.target_copy.p, gpu.target.p);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(context->Map(gpu.target_copy.p, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    std::vector<float> ours(kPixelSamples * 4);
    std::memcpy(ours.data(), mapped.pData, ours.size() * sizeof(float));
    context->Unmap(gpu.target_copy.p, 0);

    for (int index = 0; index < kPixelSamples; index++) {
        const PixelSample& sample = samples[index];
        float fog[4] = {sample.fog_color[0], sample.fog_color[1], sample.fog_color[2], sample.constants.fog[3]};
        float reference[4];
        nv2a_rc_eval(&rc, sample.constants.diffuse, sample.constants.specular, fog, sample.stage_result, reference);
        printf("pixel %d in", index);
        PrintFloats(sample.constants.diffuse, 4);
        PrintFloats(sample.constants.specular, 4);
        PrintFloats(fog, 4);
        PrintFloats(&sample.stage_result[0][0], kStages * 4);
        printf(" ours");
        PrintFloats(&ours[index * 4], 4);
        printf(" ref");
        PrintFloats(reference, 4);
        printf("\n");
    }
}

enum class Lanes { Float, Unorm8, Bgra8, Snorm16, Sint16, Uint32 };

struct InputFormat {
    Lanes lanes;
    uint32_t count;
};

InputFormat DescribeFormat(uint32_t format) {
    switch (format) {
        case DXGI_FORMAT_R32_FLOAT: return {Lanes::Float, 1};
        case DXGI_FORMAT_R32G32_FLOAT: return {Lanes::Float, 2};
        case DXGI_FORMAT_R32G32B32_FLOAT: return {Lanes::Float, 3};
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return {Lanes::Float, 4};
        case DXGI_FORMAT_B8G8R8A8_UNORM: return {Lanes::Bgra8, 4};
        case DXGI_FORMAT_R16_SNORM: return {Lanes::Snorm16, 1};
        case DXGI_FORMAT_R16G16_SNORM: return {Lanes::Snorm16, 2};
        case DXGI_FORMAT_R16G16B16A16_SNORM: return {Lanes::Snorm16, 4};
        case DXGI_FORMAT_R8_UNORM: return {Lanes::Unorm8, 1};
        case DXGI_FORMAT_R8G8_UNORM: return {Lanes::Unorm8, 2};
        case DXGI_FORMAT_R8G8B8A8_UNORM: return {Lanes::Unorm8, 4};
        case DXGI_FORMAT_R16_SINT: return {Lanes::Sint16, 1};
        case DXGI_FORMAT_R16G16_SINT: return {Lanes::Sint16, 2};
        case DXGI_FORMAT_R16G16B16A16_SINT: return {Lanes::Sint16, 4};
        case DXGI_FORMAT_R32_UINT: return {Lanes::Uint32, 1};
        default: throw std::runtime_error("the state has an input format that the test does not decode");
    }
}

void DecodeInput(uint32_t format, uint32_t decode, const uint8_t* bytes, float* out) {
    InputFormat f = DescribeFormat(format);
    float v[4] = {0, 0, 0, 1};
    int32_t whole[4] = {0, 0, 0, 1};
    uint32_t packed = 0;
    for (uint32_t i = 0; i < f.count; i++) {
        int16_t s;
        std::memcpy(&s, bytes + i * 2, sizeof(s));
        switch (f.lanes) {
            case Lanes::Float: std::memcpy(&v[i], bytes + i * 4, sizeof(float)); break;
            case Lanes::Unorm8: v[i] = bytes[i] / 255.0f; break;
            case Lanes::Bgra8: v[i] = bytes[i == 3 ? 3 : 2 - i] / 255.0f; break;
            case Lanes::Snorm16: v[i] = std::max(s / 32767.0f, -1.0f); break;
            case Lanes::Sint16: whole[i] = s; break;
            case Lanes::Uint32: std::memcpy(&packed, bytes, sizeof(packed)); break;
        }
    }
    switch (decode) {
        case gpu::kDecodeW1:
            v[3] = 1;
            break;
        case gpu::kDecodeInt:
            for (int i = 0; i < 4; i++) v[i] = static_cast<float>(whole[i]);
            break;
        case gpu::kDecodeIntW1:
            for (int i = 0; i < 3; i++) v[i] = static_cast<float>(whole[i]);
            v[3] = 1;
            break;
        case gpu::kDecodePacked: {
            int32_t x = static_cast<int32_t>(packed << 21) >> 21;
            int32_t y = static_cast<int32_t>(packed << 10) >> 21;
            int32_t z = static_cast<int32_t>(packed) >> 22;
            v[0] = std::max(x / 1023.0f, -1.0f);
            v[1] = std::max(y / 1023.0f, -1.0f);
            v[2] = std::max(z / 511.0f, -1.0f);
            v[3] = 1;
            break;
        }
        case gpu::kDecodeFloat2H:
            v[3] = v[2];
            v[2] = 0;
            break;
        default: break;
    }
    std::memcpy(out, v, sizeof(v));
}

struct OurVertex {
    float position[4];
    float diffuse[4];
    float specular[4];
    float back_diffuse[4];
    float back_specular[4];
    float coords[kStages][4];
    float fog;
};
static_assert(sizeof(OurVertex) == kVertexOutFloats * sizeof(float));

void PrintOurVertex(const OurVertex& v) {
    double w = v.position[3];
    float screen[4] = {
        static_cast<float>((v.position[0] / w + 1.0) * kTargetWidth / 2.0),
        static_cast<float>((1.0 - v.position[1] / w) * kTargetHeight / 2.0),
        static_cast<float>(v.position[2] / w * kDepthScale),
        v.position[3],
    };
    float fog_distance = 1.0f - v.fog;
    PrintFloats(screen, 4);
    PrintFloats(v.diffuse, 4);
    PrintFloats(v.specular, 4);
    PrintFloats(&fog_distance, 1);
    PrintFloats(&v.coords[0][0], kStages * 4);
}

void RunVertex(Gpu& gpu, const StateFile& state) {
    const auto& program_words = state.List("program");
    if (program_words.empty() || program_words.size() % 4) throw std::runtime_error("the program is not whole instructions");
    if (program_words.size() / 4 > NV2A_VSH_SLOTS) throw std::runtime_error("the program is longer than program memory");
    uint16_t regs = static_cast<uint16_t>(state.Word("regs"));
    const auto& decode_words = state.Words("decode", 2);
    uint64_t decode = static_cast<uint64_t>(decode_words[0]) << 32 | decode_words[1];
    const auto& constant_words = state.Words("constants", kVertexConstants * 4);
    std::vector<float> constants(kVertexConstants * 4);
    for (size_t i = 0; i < constants.size(); i++) constants[i] = FromBits(constant_words[i]);

    uint32_t count = 1;
    for (const StateInput& input : state.inputs) count = std::max(count, input.vertex + 1);
    std::vector<uint8_t> raw[kInputRegisters];
    uint32_t formats[kInputRegisters] = {};
    for (const StateInput& input : state.inputs) {
        if (input.reg >= kInputRegisters) throw std::runtime_error("the state has an input register above 15");
        raw[input.reg].resize(size_t(count) * kInputBytes);
        formats[input.reg] = input.format;
        std::memcpy(&raw[input.reg][size_t(input.vertex) * kInputBytes], input.bytes.data(),
                    std::min<size_t>(input.bytes.size(), kInputBytes));
    }

    std::vector<uint32_t> program(program_words);
    Com<ID3DBlob> code;
    Compile(gpu::VertexProgramHlsl(program, regs, decode), "vs_5_0", code);
    Com<ID3D11VertexShader> shader;
    Check(gpu.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.Out()),
          "CreateVertexShader");
    const D3D11_SO_DECLARATION_ENTRY outputs[] = {
        {0, "SV_Position", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0},    {0, "COLOR", 1, 0, 4, 0},    {0, "COLOR", 2, 0, 4, 0},
        {0, "COLOR", 3, 0, 4, 0},       {0, "TEXCOORD", 0, 0, 4, 0}, {0, "TEXCOORD", 1, 0, 4, 0}, {0, "TEXCOORD", 2, 0, 4, 0},
        {0, "TEXCOORD", 3, 0, 4, 0},    {0, "TEXCOORD", 4, 0, 1, 0},
    };
    UINT stride = sizeof(OurVertex);
    Com<ID3D11GeometryShader> stream;
    Check(gpu.device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(), outputs,
                                                           static_cast<UINT>(std::size(outputs)), &stride, 1,
                                                           D3D11_SO_NO_RASTERIZED_STREAM, nullptr, stream.Out()),
          "CreateGeometryShaderWithStreamOutput");

    std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
    Com<ID3D11Buffer> buffers[kInputRegisters];
    ID3D11Buffer* bound[kInputRegisters] = {};
    UINT strides[kInputRegisters] = {};
    UINT offsets[kInputRegisters] = {};
    for (UINT reg = 0; reg < kInputRegisters; reg++) {
        if (!((regs >> reg) & 1)) continue;
        if (raw[reg].empty()) throw std::runtime_error("the state has no input for a register that the draw supplies");
        elements.push_back({"ATTR", reg, static_cast<DXGI_FORMAT>(formats[reg]), reg, 0, D3D11_INPUT_PER_VERTEX_DATA, 0});
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(raw[reg].size());
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = raw[reg].data();
        Check(gpu.device->CreateBuffer(&desc, &data, buffers[reg].Out()), "CreateBuffer");
        bound[reg] = buffers[reg].p;
        strides[reg] = kInputBytes;
    }
    Com<ID3D11InputLayout> layout;
    if (!elements.empty()) {
        Check(gpu.device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), code->GetBufferPointer(),
                                            code->GetBufferSize(), layout.Out()),
              "CreateInputLayout");
    }
    Com<ID3D11Buffer> captured;
    Com<ID3D11Buffer> captured_copy;
    MakeBuffer(gpu, size_t(count) * stride, D3D11_BIND_STREAM_OUTPUT, D3D11_USAGE_DEFAULT, captured);
    MakeBuffer(gpu, size_t(count) * stride, 0, D3D11_USAGE_STAGING, captured_copy);

    gpu::DrawConstants draw{};
    draw.surf[0] = kTargetWidth;
    draw.surf[1] = kTargetHeight;
    draw.surf[2] = 1.0f / kDepthScale;
    draw.surf[3] = 1.0f;
    draw.fog[1] = 1.0f;
    draw.fog[3] = kFogTableLinear;

    ID3D11DeviceContext* context = gpu.context.p;
    context->UpdateSubresource(gpu.vertex_constants.p, 0, nullptr, constants.data(), 0, 0);
    context->UpdateSubresource(gpu.draw_constants.p, 0, nullptr, &draw, 0, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->IASetInputLayout(layout.p);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    context->IASetVertexBuffers(0, kInputRegisters, bound, strides, offsets);
    context->VSSetShader(shader.p, nullptr, 0);
    ID3D11Buffer* draw_buffers[2] = {gpu.vertex_constants.p, gpu.draw_constants.p};
    context->VSSetConstantBuffers(0, 2, draw_buffers);
    context->GSSetShader(stream.p, nullptr, 0);
    context->PSSetShader(nullptr, nullptr, 0);
    UINT start = 0;
    context->SOSetTargets(1, &captured.p, &start);
    context->Draw(count, 0);
    context->SOSetTargets(0, nullptr, nullptr);
    context->GSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* none[kInputRegisters] = {};
    context->IASetVertexBuffers(0, kInputRegisters, none, offsets, offsets);
    context->CopyResource(captured_copy.p, captured.p);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(context->Map(captured_copy.p, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    std::vector<OurVertex> ours(count);
    std::memcpy(ours.data(), mapped.pData, size_t(count) * stride);
    context->Unmap(captured_copy.p, 0);

    const uint32_t empty[4] = {};
    for (uint32_t slot = 0; slot < NV2A_VSH_SLOTS; slot++) {
        nv2a_vsh_set_instruction(slot, slot * 4 < program.size() ? &program[slot * 4] : empty);
    }
    for (uint32_t i = 0; i < kVertexConstants; i++) nv2a_vsh_set_constant(i, &constants[i * 4]);
    nv2a_vsh_set_cxt_write(0);
    nv2a_vsh_set_start_slot(0);
    for (uint32_t vertex = 0; vertex < count; vertex++) {
        float in[NV2A_VSH_INPUTS][4];
        for (int reg = 0; reg < kInputRegisters; reg++) {
            float unset[4] = {0, 0, 0, 1};
            if (reg == kDiffuseRegister) unset[0] = unset[1] = unset[2] = 1;
            std::memcpy(in[reg], unset, sizeof(unset));
            if (!((regs >> reg) & 1)) continue;
            DecodeInput(formats[reg], static_cast<uint32_t>(decode >> (reg * 4)) & 15,
                        &raw[reg][size_t(vertex) * kInputBytes], in[reg]);
        }
        Nv2aVshOutput reference{};
        if (!nv2a_vsh_run(in, &reference)) throw std::runtime_error("the program has no last instruction");
        printf("vertex %u in", vertex);
        PrintFloats(&in[0][0], kInputRegisters * 4);
        printf(" ours");
        PrintOurVertex(ours[vertex]);
        printf(" ref");
        PrintFloats(reference.pos, 4);
        PrintFloats(reference.d0, 4);
        PrintFloats(reference.d1, 4);
        PrintFloats(reference.fog, 1);
        PrintFloats(&reference.tex[0][0], kStages * 4);
        printf("\n");
    }
}

}

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: host <file with one state path per line> <seed>\n");
        return 2;
    }
    Gpu gpu;
    try {
        MakeGpu(gpu);
    } catch (const std::exception& e) {
        fprintf(stderr, "%s\n", e.what());
        return 2;
    }
    uint64_t seed = std::stoull(argv[2]);
    std::ifstream list(argv[1]);
    std::string path;
    while (std::getline(list, path)) {
        if (path.empty()) continue;
        printf("state %s\n", path.c_str());
        try {
            StateFile state = ReadState(path);
            if (state.kind == "pixel") RunPixel(gpu, state, seed);
            else if (state.kind == "vertex") RunVertex(gpu, state);
            else throw std::runtime_error("the state is neither pixel nor vertex");
        } catch (const std::exception& e) {
            std::string text = e.what();
            std::replace(text.begin(), text.end(), '\n', ' ');
            printf("error %s\n", text.c_str());
        }
        fflush(stdout);
    }
    return 0;
}
