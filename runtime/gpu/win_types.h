#pragma once
// The few Windows and Direct3D names the code shared by every renderer uses, for the hosts that have no Windows SDK.
// Windows takes the real ones from its own headers.
#if !defined(_WIN32)
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

using LONG = int32_t;
using UINT = uint32_t;
// The game window, an SDL_Window off Windows.
using HWND = void*;

struct RECT {
    LONG left;
    LONG top;
    LONG right;
    LONG bottom;
};

// The formats the runtime names, with the numbers DXGI gives them: pipeline keys and frame captures hold the numbers.
enum DXGI_FORMAT : unsigned {
    DXGI_FORMAT_UNKNOWN = 0,
    DXGI_FORMAT_R32G32B32A32_FLOAT = 2,
    DXGI_FORMAT_R32G32B32_FLOAT = 6,
    DXGI_FORMAT_R16G16B16A16_SNORM = 13,
    DXGI_FORMAT_R16G16B16A16_SINT = 14,
    DXGI_FORMAT_R32G32_FLOAT = 16,
    DXGI_FORMAT_R32G8X24_TYPELESS = 19,
    DXGI_FORMAT_D32_FLOAT_S8X24_UINT = 20,
    DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS = 21,
    DXGI_FORMAT_R10G10B10A2_UNORM = 24,
    DXGI_FORMAT_R8G8B8A8_UNORM = 28,
    DXGI_FORMAT_R16G16_SNORM = 37,
    DXGI_FORMAT_R16G16_SINT = 38,
    DXGI_FORMAT_R32_FLOAT = 41,
    DXGI_FORMAT_R32_UINT = 42,
    DXGI_FORMAT_R8G8_UNORM = 49,
    DXGI_FORMAT_R16_SNORM = 58,
    DXGI_FORMAT_R16_SINT = 59,
    DXGI_FORMAT_R8_UNORM = 61,
    DXGI_FORMAT_BC1_UNORM = 71,
    DXGI_FORMAT_BC2_UNORM = 74,
    DXGI_FORMAT_BC3_UNORM = 77,
    DXGI_FORMAT_B8G8R8A8_UNORM = 87,
    DXGI_FORMAT_BC7_UNORM = 98,
};

enum D3D_PRIMITIVE_TOPOLOGY {
    D3D_PRIMITIVE_TOPOLOGY_POINTLIST = 1,
    D3D_PRIMITIVE_TOPOLOGY_LINELIST = 2,
    D3D_PRIMITIVE_TOPOLOGY_LINESTRIP = 3,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST = 4,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP = 5,
};

// A compiled shader's bytes, counted as a COM object is.
struct ID3DBlob {
    explicit ID3DBlob(size_t size) : bytes(size) {}
    void* GetBufferPointer() { return bytes.data(); }
    size_t GetBufferSize() const { return bytes.size(); }
    void AddRef() { refs++; }
    void Release() {
        if (--refs == 0) delete this;
    }

private:
    std::vector<uint8_t> bytes;
    std::atomic<uint32_t> refs{1};
};

namespace Microsoft::WRL {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    // Takes over the caller's reference, unlike the Windows class: only the code that makes an object uses it.
    explicit ComPtr(T* owned) : p_(owned) {}
    ComPtr(const ComPtr& o) : p_(o.p_) {
        if (p_) p_->AddRef();
    }
    ComPtr(ComPtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ~ComPtr() { Reset(); }
    ComPtr& operator=(ComPtr o) noexcept {
        T* held = p_;
        p_ = o.p_;
        o.p_ = held;
        return *this;
    }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void Reset() {
        if (p_) p_->Release();
        p_ = nullptr;
    }

private:
    T* p_ = nullptr;
};

}  // namespace Microsoft::WRL
#endif
