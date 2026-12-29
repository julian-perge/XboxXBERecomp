#pragma once
// HLSL to SPIR-V for the Vulkan renderer, with DXC's dxcompiler.dll beside the exe
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3dcommon.h>
#include <wrl/client.h>
#else
// Microsoft ships DXC for Windows only: the other hosts compile with glslang's HLSL front end.
#include "gpu/win_types.h"
#endif

#include <cstddef>
#include <cstdint>
#include <string>

namespace gpu {

// b registers bind from 0, t registers from kSpirvTextureBinding and s registers from kSpirvSamplerBinding
constexpr uint32_t kSpirvTextureBinding = 4;
constexpr uint32_t kSpirvSamplerBinding = 8;

// profile as vs_6_0; null with the compiler's errors when it fails
Microsoft::WRL::ComPtr<ID3DBlob> CompileSpirv(const std::string& src, const std::string& entry,
                                              const std::string& profile, std::string& errors);

// The compiler, its version and the settings of CompileSpirv as one line. The shader cache on disk puts it into the key
// of each module, so a module that another compiler made is not used.
std::string SpirvCompilerId();

// a blob that holds a copy of the bytes, as CompileSpirv returns one
Microsoft::WRL::ComPtr<ID3DBlob> SpirvBlob(const void* data, size_t bytes);

}  // namespace gpu
