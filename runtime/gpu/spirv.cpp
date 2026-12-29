// HLSL to SPIR-V for the Vulkan renderer, with DXC beside the exe
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// IUnknown and IStream, which a lean windows.h leaves out
#include <objidl.h>
// CoTaskMemFree, for the commit name that DXC gives
#include <objbase.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <cstring>
#include <iterator>
#include <string>

#include "gpu/spirv.h"

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

DxcCreateInstanceProc Dxc() {
    static DxcCreateInstanceProc create = [] {
        HMODULE m = LoadLibraryW(L"dxcompiler.dll");
        auto proc = m ? reinterpret_cast<void*>(GetProcAddress(m, "DxcCreateInstance")) : nullptr;
        return reinterpret_cast<DxcCreateInstanceProc>(proc);
    }();
    return create;
}

std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// Raise this when a change to the arguments of CompileSpirv makes other modules, so that the disk cache drops the old ones.
constexpr int kSettings = 1;

}  // namespace

std::string SpirvCompilerId() {
    std::string id = "dxc";
    ComPtr<IDxcCompiler3> compiler;
    if (Dxc() && SUCCEEDED(Dxc()(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)))) {
        // DXC gives only the major and minor version, which several of its releases share: the commit tells them apart
        ComPtr<IDxcVersionInfo> version;
        UINT32 major = 0;
        UINT32 minor = 0;
        if (SUCCEEDED(compiler.As(&version)) && SUCCEEDED(version->GetVersion(&major, &minor)))
            id += " " + std::to_string(major) + "." + std::to_string(minor);
        ComPtr<IDxcVersionInfo2> commit;
        UINT32 count = 0;
        char* name = nullptr;
        if (SUCCEEDED(compiler.As(&commit)) && SUCCEEDED(commit->GetCommitInfo(&count, &name)) && name) {
            id += " " + std::to_string(count) + " " + name;
            CoTaskMemFree(name);
        }
    }
    return id + " settings " + std::to_string(kSettings);
}

ComPtr<ID3DBlob> SpirvBlob(const void* data, size_t bytes) {
    ComPtr<ID3DBlob> code;
    if (FAILED(D3DCreateBlob(bytes, &code))) return nullptr;
    std::memcpy(code->GetBufferPointer(), data, bytes);
    return code;
}

ComPtr<ID3DBlob> CompileSpirv(const std::string& src, const std::string& entry, const std::string& profile,
                              std::string& errors) {
    // a compiler is not to be shared between threads: one per build thread
    thread_local ComPtr<IDxcCompiler3> compiler;
    if (!compiler && (!Dxc() || FAILED(Dxc()(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))))) {
        errors = "dxcompiler.dll not found";
        return nullptr;
    }
    std::wstring target = Wide(profile);
    std::wstring main = Wide(entry);
    std::wstring textures = std::to_wstring(kSpirvTextureBinding);
    std::wstring samplers = std::to_wstring(kSpirvSamplerBinding);
    // HLSL 2018 reads vectors in && and ?: as the Direct3D compiler does; SV_Position.w in pixel shaders as 1 / w;
    // every module's entry point is main, whatever the HLSL calls it
    const wchar_t* args[] = {L"-spirv", L"-T", target.c_str(), L"-E", main.c_str(), L"-HV", L"2018",
                             L"-fspv-target-env=vulkan1.1", L"-fspv-entrypoint-name=main", L"-fvk-use-dx-position-w",
                             L"-fvk-b-shift", L"0", L"0", L"-fvk-t-shift", textures.c_str(), L"0",
                             L"-fvk-s-shift", samplers.c_str(), L"0"};
    DxcBuffer buf{src.data(), src.size(), DXC_CP_UTF8};
    ComPtr<IDxcResult> result;
    HRESULT status = E_FAIL;
    HRESULT hr = compiler->Compile(&buf, args, UINT32(std::size(args)), nullptr, IID_PPV_ARGS(&result));
    if (SUCCEEDED(hr) && result) result->GetStatus(&status);
    if (FAILED(status)) {
        ComPtr<IDxcBlobUtf8> err;
        if (result) result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&err), nullptr);
        errors = err && err->GetStringLength() ? err->GetStringPointer() : "no compiler output";
        return nullptr;
    }
    ComPtr<IDxcBlob> spirv;
    result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&spirv), nullptr);
    ComPtr<ID3DBlob> code;
    if (!spirv || FAILED(D3DCreateBlob(spirv->GetBufferSize(), &code))) {
        errors = "no SPIR-V out";
        return nullptr;
    }
    std::memcpy(code->GetBufferPointer(), spirv->GetBufferPointer(), spirv->GetBufferSize());
    return code;
}

}  // namespace gpu
#else
// Off Windows glslang's HLSL front end stands in for DXC, and each DXC argument of the Windows branch has a glslang
// call below that does the same. The stage comes from the first two letters of the profile. The binding shifts take
// effect only in mapIO. Nothing stands for -HV 2018, because glslang reads one HLSL, in which && and ?: take vectors
// as they do in HLSL 2018.
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

// Homebrew and the Linux distributions build glslang with its HLSL front end, and the headers show it only with this.
#ifndef ENABLE_HLSL
#define ENABLE_HLSL 1
#endif
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include "gpu/spirv.h"

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

constexpr int kHlslVersion = 110;  // glslang wants a version number and ignores it for HLSL

// Raise this when a change to the settings of CompileSpirv makes other modules, so that the disk cache drops the old ones.
constexpr int kSettings = 1;

bool Stage(const std::string& profile, EShLanguage& stage) {
    if (profile.starts_with("vs")) stage = EShLangVertex;
    else if (profile.starts_with("ps")) stage = EShLangFragment;
    else if (profile.starts_with("gs")) stage = EShLangGeometry;
    else return false;
    return true;
}

}  // namespace

ComPtr<ID3DBlob> CompileSpirv(const std::string& src, const std::string& entry, const std::string& profile,
                              std::string& errors) {
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
    EShLanguage stage;
    if (!Stage(profile, stage)) {
        errors = "no stage for profile " + profile;
        return nullptr;
    }
    glslang::TShader shader(stage);
    const char* text = src.c_str();
    shader.setStrings(&text, 1);
    shader.setSourceEntryPoint(entry.c_str());
    shader.setEntryPoint("main");
    shader.setEnvInput(glslang::EShSourceHlsl, stage, glslang::EShClientVulkan, kHlslVersion);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    shader.setDxPositionW(true);
    shader.setHlslIoMapping(true);
    shader.setShiftBinding(glslang::EResUbo, 0);
    shader.setShiftBinding(glslang::EResTexture, kSpirvTextureBinding);
    shader.setShiftBinding(glslang::EResSampler, kSpirvSamplerBinding);
    shader.setAutoMapLocations(true);
    if (!shader.parse(GetDefaultResources(), kHlslVersion, false, EShMsgDefault)) {
        errors = shader.getInfoLog();
        return nullptr;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    // Without mapIO every texture and sampler stays at its register number, on top of the constant buffers.
    if (!program.link(EShMsgDefault) || !program.mapIO()) {
        errors = program.getInfoLog();
        return nullptr;
    }
    std::vector<uint32_t> words;
    // HLSL hands textures and samplers to functions, which SPIR-V forbids: SPIRV-Tools inlines those calls away.
    glslang::SpvOptions options;
    options.disableOptimizer = false;
    glslang::GlslangToSpv(*program.getIntermediate(stage), words, &options);
    if (words.empty()) {
        errors = "no SPIR-V out";
        return nullptr;
    }
    return SpirvBlob(words.data(), words.size() * sizeof(uint32_t));
}

std::string SpirvCompilerId() {
    glslang::Version v = glslang::GetVersion();
    return "glslang " + std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch) +
           (v.flavor ? v.flavor : "") + " settings " + std::to_string(kSettings);
}

ComPtr<ID3DBlob> SpirvBlob(const void* data, size_t bytes) {
    ComPtr<ID3DBlob> code(new ID3DBlob(bytes));
    std::memcpy(code->GetBufferPointer(), data, bytes);
    return code;
}

}  // namespace gpu
#endif
