// The title's Direct3D 8 calls drawn with Vulkan
#include "gpu/vulkan_api.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <cstdlib>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "app/platform.h"
#endif

#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#ifdef _WIN32
#include <backends/imgui_impl_win32.h>
#else
#include <backends/imgui_impl_sdl3.h>
#endif

#include "app/app.h"
#include "bridge/bridge.h"
#include "core/diag.h"
#include "core/log.h"
#include "gpu/backend_common.h"
#include "gpu/build_threads.h"
#include "gpu/spirv.h"
#include "gpu/stand_in.h"
#include "gpu/texturedumper.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

constexpr int kFrames = 3;
constexpr uint64_t kUploadSize = 64ull << 20;
// a draw with less than this left in the ring submits first
constexpr uint64_t kUploadReserve = 8ull << 20;
constexpr VkDeviceSize kBlockBytes = 64ull << 20;  // device memory taken at a time
constexpr size_t kSamplersMax = 2048;
constexpr uint32_t kPassConstantBytes = 256;
constexpr uint32_t kStages = 4;
constexpr uint64_t kStaleFrames = 8;  // frames a target may go unused and still be read back
constexpr uint32_t kQueries = 8192;  // occlusion queries in flight, several frames of counted draws
constexpr uint32_t kNoQuery = ~0u;
constexpr VkFormat kSwapFormat = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat kDepthVk = VK_FORMAT_D32_SFLOAT_S8_UINT;  // kDepthFormat
constexpr VkImageLayout kAttachment = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout kReadOnly = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
constexpr VkImageLayout kCopySource = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr VkImageLayout kCopyDest = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr VkMemoryPropertyFlags kHostWrite = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags kHostRead = kHostWrite | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
constexpr VkBufferUsageFlags kRingUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                          VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr VkImageUsageFlags kTextureUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kColorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kDepthUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkColorComponentFlags kAllChannels =
    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

// Vulkan renderers started and not yet gone: VulkanSupported leaves the loaded functions to them
std::atomic<int> g_started{0};

#if !defined(_WIN32)
// The window's size in pixels, under the name the renderer asks Windows by. SDL's video calls belong to the window
// thread, so the size comes from the copy that thread keeps.
void GetClientRect(HWND, RECT* rc) {
    app::platform::Size size = app::platform::ClientSize();
    *rc = {0, 0, LONG(size.width), LONG(size.height)};
}
#endif

// The disk cache: shadercache/ beside the executable holds one SPIR-V file for each shader the renderer compiled, and
// the driver's pipeline cache in pipeline.bin, so that the next start compiles neither again. Each file starts with a
// head that holds the size and a hash of the data after it. A file whose head does not match its data, such as a file
// that was cut short, is read as no file, and the next write replaces it.
namespace fs = std::filesystem;

constexpr uint32_t kSpirvFileMagic = 0x31565053;  // "SPV1"
constexpr uint32_t kSpirvMagic = 0x07230203;
constexpr char kPipelineFileMagic[8] = {'X', 'B', 'E', 'P', 'I', 'P', 'E', '1'};
// The pipeline cache is written once no new pipeline was made for this long, so that a scene that makes many
// pipelines at once is written once, after it loaded.
constexpr auto kPipelineQuiet = std::chrono::seconds(2);

struct SpirvFileHead {
    uint32_t magic;
    uint32_t bytes;
    uint64_t key;
    uint64_t hash;
};

// Vulkan's own header at the start of the data names the device and the driver. This head adds the driver version
// and the pointer size, which a driver can leave out of its cache UUID.
struct PipelineFileHead {
    char magic[8];
    uint32_t vendor;
    uint32_t device;
    uint32_t driver;
    uint32_t pointer_bytes;
    uint8_t uuid[VK_UUID_SIZE];
    uint64_t bytes;
    uint64_t hash;
};

bool ReadWholeFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

// The data goes to a temporary file that is then renamed over the old one, so that a second copy of the game that
// reads the file at the same time gets the whole old file or the whole new one. When two copies write it, the last
// rename wins.
bool WriteWholeFile(const fs::path& path, const void* head, size_t head_bytes, const void* data, size_t bytes) {
    static const uint64_t process = (uint64_t(std::random_device{}()) << 32) | std::random_device{}();
    static std::atomic<uint64_t> serial{0};
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    char tail[40];
    std::snprintf(tail, sizeof(tail), ".%016llx.%llu.tmp", (unsigned long long)process,
                  (unsigned long long)serial.fetch_add(1));
    fs::path tmp = path;
    tmp += tail;
    bool ok;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(static_cast<const char*>(head), std::streamsize(head_bytes));
        f.write(static_cast<const char*>(data), std::streamsize(bytes));
        f.close();
        ok = !f.fail();
    }
    if (ok) fs::rename(tmp, path, ec);
    if (!ok || ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

// A game that ends between the write of a temporary file and its rename leaves the file behind, under a name that no
// later start uses again. One that is older than any write takes is removed.
void RemoveStaleTempFiles(const fs::path& dir) {
    std::error_code ec;
    auto now = fs::file_time_type::clock::now();
    for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
        std::error_code fec;
        if (e.path().extension() == ".tmp" && e.is_regular_file(fec) &&
            now - e.last_write_time(fec) > std::chrono::minutes(10))
            fs::remove(e.path(), fec);
    }
}

fs::path SpirvFile(const fs::path& dir, uint64_t key) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.spv", (unsigned long long)key);
    return dir / "spirv" / name;
}

// null when the file is missing or does not hold the whole module of this key
ComPtr<ID3DBlob> ReadSpirvFile(const fs::path& path, uint64_t key) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file) || file.size() < sizeof(SpirvFileHead) + sizeof(uint32_t)) return nullptr;
    SpirvFileHead head;
    std::memcpy(&head, file.data(), sizeof(head));
    const uint8_t* data = file.data() + sizeof(head);
    size_t bytes = file.size() - sizeof(head);
    uint32_t first;
    std::memcpy(&first, data, sizeof(first));
    if (head.magic != kSpirvFileMagic || head.key != key || head.bytes != bytes || bytes % 4 || first != kSpirvMagic ||
        Hash(data, bytes) != head.hash)
        return nullptr;
    return SpirvBlob(data, bytes);
}

void WriteSpirvFile(const fs::path& path, uint64_t key, ID3DBlob* code) {
    SpirvFileHead head{kSpirvFileMagic, uint32_t(code->GetBufferSize()), key,
                       Hash(code->GetBufferPointer(), code->GetBufferSize())};
    WriteWholeFile(path, &head, sizeof(head), code->GetBufferPointer(), code->GetBufferSize());
}

uint32_t LittleEndian32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

PipelineFileHead PipelineHead(const VkPhysicalDeviceProperties& p) {
    PipelineFileHead head{};
    std::memcpy(head.magic, kPipelineFileMagic, sizeof(head.magic));
    head.vendor = p.vendorID;
    head.device = p.deviceID;
    head.driver = p.driverVersion;
    head.pointer_bytes = uint32_t(sizeof(void*));
    std::memcpy(head.uuid, p.pipelineCacheUUID, VK_UUID_SIZE);
    return head;
}

// The pipeline cache data in the file, or empty with the reason. Vulkan accepts only the whole data that
// vkGetPipelineCacheData gave on the same device and driver, so the file is checked before the driver sees it.
std::vector<uint8_t> ReadPipelineFile(const fs::path& path, const VkPhysicalDeviceProperties& p, const char*& why) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file)) {
        why = "none yet";
        return {};
    }
    PipelineFileHead want = PipelineHead(p);
    PipelineFileHead head;
    if (file.size() < sizeof(head) + sizeof(VkPipelineCacheHeaderVersionOne)) {
        why = "damaged";
        return {};
    }
    std::memcpy(&head, file.data(), sizeof(head));
    const uint8_t* data = file.data() + sizeof(head);
    size_t bytes = file.size() - sizeof(head);
    if (std::memcmp(head.magic, want.magic, sizeof(head.magic)) || head.bytes != bytes ||
        Hash(data, bytes) != head.hash) {
        why = "damaged";
        return {};
    }
    // VkPipelineCacheHeaderVersionOne, its fields written least significant byte first
    if (head.vendor != want.vendor || head.device != want.device || head.driver != want.driver ||
        head.pointer_bytes != want.pointer_bytes || std::memcmp(head.uuid, want.uuid, VK_UUID_SIZE) ||
        LittleEndian32(data) != 32 || LittleEndian32(data + 4) != VK_PIPELINE_CACHE_HEADER_VERSION_ONE ||
        LittleEndian32(data + 8) != p.vendorID || LittleEndian32(data + 12) != p.deviceID ||
        std::memcmp(data + 16, p.pipelineCacheUUID, VK_UUID_SIZE)) {
        why = "made by another device or driver";
        return {};
    }
    why = nullptr;
    return std::vector<uint8_t>(data, data + bytes);
}

VkFormat Vk(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8_UNORM: return VK_FORMAT_R8G8_UNORM;
        case DXGI_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
        case DXGI_FORMAT_BC1_UNORM: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case DXGI_FORMAT_BC2_UNORM: return VK_FORMAT_BC2_UNORM_BLOCK;
        case DXGI_FORMAT_BC3_UNORM: return VK_FORMAT_BC3_UNORM_BLOCK;
        case DXGI_FORMAT_BC7_UNORM: return VK_FORMAT_BC7_UNORM_BLOCK;
        case DXGI_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
        case DXGI_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
        case DXGI_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case DXGI_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
        case DXGI_FORMAT_R16_SNORM: return VK_FORMAT_R16_SNORM;
        case DXGI_FORMAT_R16G16_SNORM: return VK_FORMAT_R16G16_SNORM;
        case DXGI_FORMAT_R16G16B16A16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
        case DXGI_FORMAT_R16_SINT: return VK_FORMAT_R16_SINT;
        case DXGI_FORMAT_R16G16_SINT: return VK_FORMAT_R16G16_SINT;
        case DXGI_FORMAT_R16G16B16A16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
        case DXGI_FORMAT_R10G10B10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        default: return VK_FORMAT_UNDEFINED;
    }
}

VkBlendFactor Blend(uint32_t v, bool alpha) {
    switch (v) {
        case 0: return VK_BLEND_FACTOR_ZERO;
        case 1: return VK_BLEND_FACTOR_ONE;
        case 0x300: return alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
        case 0x301: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 0x302: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 0x303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 0x304: return VK_BLEND_FACTOR_DST_ALPHA;
        case 0x305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case kBlendDestColor: return alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
        case 0x307: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 0x308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 0x8001: case 0x8003: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 0x8002: case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        default: return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp BlendOp(uint32_t v) {
    switch (v) {
        case 0x800A: return VK_BLEND_OP_SUBTRACT;
        case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 0x8007: return VK_BLEND_OP_MIN;
        case 0x8008: return VK_BLEND_OP_MAX;
        default: return VK_BLEND_OP_ADD;
    }
}

VkPipelineColorBlendAttachmentState BlendState(bool enable, uint32_t src, uint32_t dst, uint32_t op, uint32_t mask) {
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = enable;
    blend.srcColorBlendFactor = Blend(src, false);
    blend.dstColorBlendFactor = Blend(dst, false);
    blend.colorBlendOp = BlendOp(op);
    blend.srcAlphaBlendFactor = Blend(src, true);
    blend.dstAlphaBlendFactor = Blend(dst, true);
    blend.alphaBlendOp = BlendOp(op);
    blend.colorWriteMask = mask;
    return blend;
}

// CmpFunc counts from 1 as Direct3D does, Vulkan from 0
VkCompareOp Cmp(uint32_t v) { return VkCompareOp(CmpFunc(v) - 1); }

// a D3DCMP test on reversed depth: less and greater trade places
VkCompareOp ReversedCmp(uint32_t v) {
    static const uint8_t mirror[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return VkCompareOp(mirror[CmpFunc(v) - 1]);
}

VkStencilOp StencilOp(uint32_t v) {
    switch (v) {
        case 0: return VK_STENCIL_OP_ZERO;
        case 0x1E01: return VK_STENCIL_OP_REPLACE;
        case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 0x150A: return VK_STENCIL_OP_INVERT;
        case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default: return VK_STENCIL_OP_KEEP;
    }
}

VkSamplerAddressMode Address(uint32_t v) {
    switch (v) {
        case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 3: case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkPrimitiveTopology Topology(const Assembled& a) {
    if (a.topology == Topology::Points) return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    if (a.topology == Topology::Lines) {
        return a.strip ? VK_PRIMITIVE_TOPOLOGY_LINE_STRIP : VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    }
    return a.strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

// a pipeline's topology class, PsoKey::topo; draws set the strip or list kind
VkPrimitiveTopology TopologyClass(uint32_t topo) {
    if (topo == uint32_t(Topology::Points)) return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    return topo == uint32_t(Topology::Lines) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

bool Compressed(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_BC1_UNORM || f == DXGI_FORMAT_BC2_UNORM || f == DXGI_FORMAT_BC3_UNORM ||
           f == DXGI_FORMAT_BC7_UNORM;
}

// bytes of a 4x4 block for the compressed formats, else of a texel
uint32_t FormatBytes(DXGI_FORMAT f) {
    if (f == DXGI_FORMAT_BC1_UNORM) return 8;
    return Compressed(f) ? 16 : 4;
}

VkRect2D Rect(const RECT& r) {
    uint32_t w = uint32_t(std::max<LONG>(r.right - r.left, 0));
    uint32_t h = uint32_t(std::max<LONG>(r.bottom - r.top, 0));
    return {{r.left, r.top}, {w, h}};
}

bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
    auto named = [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; };
    return std::any_of(list.begin(), list.end(), named);
}

// a piece of a block of device memory, and where the CPU sees it when the block is mapped
struct Allocation {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
    uint8_t* map = nullptr;
    int block = -1;
};

// device memory in kBlockBytes blocks handed out first fit, buffers and images in blocks of their own kind (their
// granularity); a resource over half a block takes a block of its own
class Memory {
public:
    void Init(VkPhysicalDevice pd, VkDevice dev) {
        vkGetPhysicalDeviceMemoryProperties(pd, &props_);
        dev_ = dev;
    }
    bool Allocate(const VkMemoryRequirements& r, VkMemoryPropertyFlags want, bool linear, Allocation& out);
    void Free(Allocation& a);
    void Release();

private:
    struct Block {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* map = nullptr;
        uint32_t type = 0;
        bool linear = false;
        bool own = false;
        std::map<VkDeviceSize, VkDeviceSize> free;  // offset to size
    };
    int Type(uint32_t bits, VkMemoryPropertyFlags want) const;
    int NewBlock(uint32_t type, VkDeviceSize size, bool linear, bool own);
    static bool Carve(Block& b, const VkMemoryRequirements& r, VkDeviceSize& at);

    VkDevice dev_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties props_{};
    std::vector<Block> blocks_;
};

int Memory::Type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < props_.memoryTypeCount; i++) {
        if ((bits >> i & 1) && (props_.memoryTypes[i].propertyFlags & want) == want) return int(i);
    }
    return -1;
}

// an empty slot is used again
int Memory::NewBlock(uint32_t type, VkDeviceSize size, bool linear, bool own) {
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = size;
    ai.memoryTypeIndex = type;
    Block b;
    if (vkAllocateMemory(dev_, &ai, nullptr, &b.memory) != VK_SUCCESS) return -1;
    if (props_.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        void* p = nullptr;
        vkMapMemory(dev_, b.memory, 0, VK_WHOLE_SIZE, 0, &p);
        b.map = static_cast<uint8_t*>(p);
    }
    b.type = type;
    b.linear = linear;
    b.own = own;
    if (!own) b.free[0] = size;
    auto empty = std::find_if(blocks_.begin(), blocks_.end(), [](const Block& o) { return !o.memory; });
    if (empty != blocks_.end()) {
        *empty = std::move(b);
        return int(empty - blocks_.begin());
    }
    blocks_.push_back(std::move(b));
    return int(blocks_.size() - 1);
}

// first fit of r in b's free ranges, the rest of the range kept free
bool Memory::Carve(Block& b, const VkMemoryRequirements& r, VkDeviceSize& at) {
    for (auto it = b.free.begin(); it != b.free.end(); ++it) {
        VkDeviceSize first = it->first;
        VkDeviceSize end = first + it->second;
        VkDeviceSize start = (first + r.alignment - 1) & ~(r.alignment - 1);
        if (start + r.size > end) continue;
        b.free.erase(it);
        if (start > first) b.free[first] = start - first;
        if (start + r.size < end) b.free[start + r.size] = end - start - r.size;
        at = start;
        return true;
    }
    return false;
}

bool Memory::Allocate(const VkMemoryRequirements& r, VkMemoryPropertyFlags want, bool linear, Allocation& out) {
    int type = Type(r.memoryTypeBits, want);
    if (type < 0) return false;
    bool own = r.size > kBlockBytes / 2;
    VkDeviceSize at = 0;
    int index = -1;
    for (size_t i = 0; !own && i < blocks_.size(); i++) {
        Block& b = blocks_[i];
        bool fits = b.memory && !b.own && b.type == uint32_t(type) && b.linear == linear;
        if (fits && Carve(b, r, at)) {
            index = int(i);
            break;
        }
    }
    if (index < 0) {
        index = NewBlock(uint32_t(type), own ? r.size : kBlockBytes, linear, own);
        if (index < 0) return false;
        if (!own && !Carve(blocks_[size_t(index)], r, at)) return false;
    }
    Block& b = blocks_[size_t(index)];
    out = {b.memory, at, r.size, b.map ? b.map + at : nullptr, index};
    return true;
}

// the range goes back, joined to its free neighbours; a block of its own goes whole
void Memory::Free(Allocation& a) {
    if (a.block < 0) return;
    Block& b = blocks_[size_t(a.block)];
    if (b.own) {
        vkFreeMemory(dev_, b.memory, nullptr);
        b = Block{};
        a = {};
        return;
    }
    VkDeviceSize start = a.offset;
    VkDeviceSize size = a.size;
    auto next = b.free.lower_bound(start);
    if (next != b.free.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == start) {
            start = prev->first;
            size += prev->second;
            b.free.erase(prev);
        }
    }
    if (next != b.free.end() && start + size == next->first) {
        size += next->second;
        b.free.erase(next);
    }
    b.free[start] = size;
    a = {};
}

void Memory::Release() {
    for (Block& b : blocks_) {
        if (b.memory) vkFreeMemory(dev_, b.memory, nullptr);
    }
    blocks_.clear();
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    Allocation mem;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;    // what shaders read: the colour, or a depth image's depth
    VkImageView attach = VK_NULL_HANDLE;  // a depth image's depth and stencil as an attachment
    Allocation mem;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t w = 0;
    uint32_t h = 0;
};

// what CreateImage makes: 3D with depth over 1, a cube with six faces
struct ImageDesc {
    VkFormat format;
    uint32_t w;
    uint32_t h;
    VkImageUsageFlags usage;
    uint32_t depth = 1;
    uint32_t levels = 1;
    bool cube = false;
};

// what a frame lets go of once the GPU is past it
struct Garbage {
    std::vector<Image> images;
    std::vector<Buffer> buffers;
    std::vector<VkSampler> samplers;
};

// a piece of the frame's upload ring, or of a buffer of its own for what does not fit
struct Alloc {
    VkBuffer buffer;
    VkDeviceSize offset;
    uint8_t* cpu;
};

struct Target : TargetBase {
    Image img;
    Image fb;  // a copy read by draws that sample the target they render to
};

struct Tex {
    Image img;
    TextureDesc d;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t levels = 1;
    uint32_t w = 0;  // as created, BC sizes rounded up to whole blocks
    uint32_t h = 0;
    uint64_t sig = 0;
    uint64_t frame = 0;
    uint64_t palette = 0;  // hash of the colours a P8 texture was decoded with
    Tex* swap = nullptr;        // the texture pack's image drawn in its place
    uint64_t pack_key = 0;      // its pack image is still loading
    uint32_t pack_gen = 0;      // texturedumper::Generation the key was taken at, 0 after new bytes
};

// a draw's four texture stages: BindStageTexturesAndTargets fills them, the constants, views and samplers read them
struct DrawTextures : StageInfo {
    VkImageView view[kStages];
    uint32_t levels[kStages];  // mip levels of the view
};

// what a draw or a pass binds: the constants at b0 and b1, views at t0 to t3, samplers at s0 to s3
struct Bindings {
    VkDescriptorBufferInfo cb[2];
    VkImageView views[kStages];
    VkSampler samplers[kStages];
};

// what the last draw set on the command buffer, so the next one sets only what differs; anything else that sets them
// clears it
struct DrawBinds {
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool pushed = false;  // bindings is what the pushed descriptor set holds
    Bindings bindings{};
    bool rasterizer = false;  // viewport and scissor hold
    VkViewport viewport{};
    VkRect2D scissor{};
    bool output = false;  // blend and stencil hold
    float blend[4] = {};
    uint32_t stencil = 0;
    bool assembly = false;  // topology holds
    VkPrimitiveTopology topology{};
};

// a sampler as a stage asks for it: filters, address modes, anisotropy, the comparison (+1, 0 for none), level range
// and the border colour, which is left zero unless an address mode reads it
struct SamplerDesc {
    uint32_t min;
    uint32_t mag;
    uint32_t mip;
    uint32_t u;
    uint32_t v;
    uint32_t w;
    uint32_t aniso;
    uint32_t compare;
    float bias;
    float min_lod;
    float max_lod;
    float border[4];
};

// a full screen pass's pipeline: its source and entry points, the target's format, its blend and the channels it
// writes; an undefined format writes depth alone
struct PassKey {
    const char* hlsl;
    const char* vs;
    const char* ps;
    VkFormat format;
    bool over = false;  // premultiplied colour over the target, which keeps its alpha
    VkColorComponentFlags mask = kAllChannels;
};

// Shrink's settings past the source and the size
struct ShrinkOptions {
    uint32_t taps = 1;
    float mul = 1;
    float u0 = 0, du = 1;  // the columns of the source to take, over its width
};

using ModuleBuild = std::shared_ptr<Build<VkShaderModule>>;
using PipelineBuild = std::shared_ptr<Build<VkPipeline>>;

// gs: points drawn as quads, null for all else
struct StageModules {
    VkShaderModule vs;
    VkShaderModule gs;
    VkShaderModule ps;
};

struct StandInDraw {
    bool used = false;
    uint32_t vertex_bytes = 0;
    StandInStreams streams;
    StandInConstants constants;
};

// what a pipeline is made of past its shaders, the parts draws and passes differ in
struct PipelineParts {
    StageModules modules;
    const VkPipelineVertexInputStateCreateInfo* input;
    VkPrimitiveTopology topology;
    const VkPipelineRasterizationStateCreateInfo* raster;
    const VkPipelineDepthStencilStateCreateInfo* depth;
    const VkPipelineColorBlendAttachmentState* blend;  // null without a colour target
    VkFormat color;
    VkFormat depth_format;  // undefined without a depth target
    std::span<const VkDynamicState> dynamic;
};

// the core feature structs, chained; never copied, as they point at each other
struct CoreFeatures {
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
};

// the acquire and present semaphores of a frame that is shown
struct Presenting {
    VkSemaphore acquired;
    VkSemaphore rendered;
};

constexpr VkDynamicState kPassDynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
// a draw sets its strip or list kind and, with vertex buffers, their strides
constexpr VkDynamicState kDrawDynamic[] = {
    VK_DYNAMIC_STATE_VIEWPORT,           VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
constexpr uint32_t kDrawDynamicNoVertices = uint32_t(std::size(kDrawDynamic)) - 1;
constexpr VkDynamicState kStandInDynamic[] = {
    VK_DYNAMIC_STATE_VIEWPORT,             VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,      VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,   VK_DYNAMIC_STATE_CULL_MODE,
    VK_DYNAMIC_STATE_FRONT_FACE,           VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,   VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,  VK_DYNAMIC_STATE_STENCIL_OP,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,    VK_DYNAMIC_STATE_DEPTH_BIAS};

// the stages and accesses an image's layout stands for, on either side of a barrier
struct Use {
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
};

Use UseOf(VkImageLayout l, bool depth) {
    switch (l) {
        case kAttachment:
            if (depth) {
                return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
            }
            return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
        case kReadOnly: return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
        case kCopySource: return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
        case kCopyDest: return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
        // undefined and present: a swap chain image's acquire semaphore is waited at colour output
        default: return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_NONE};
    }
}

class VulkanBackend final : public Backend {
public:
    ~VulkanBackend() override;
    bool Init(uint32_t width, uint32_t height) override;
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override;
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override;
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points,
              float src_kx, float src_ky) override;
    void Present(const Surface& front) override;
    void Sync(uint32_t data, uint32_t size) override;
    void SyncLate(uint32_t data) override;
    bool DeliverLate(uint32_t data) override;
    void RecordLate(uint32_t data) override;
    // the GPU is idle after it: every report asked for so far is written, as a title waiting on one expects
    void Flush() override {
        Submit(true);
        DeliverReports();
    }
    void SetGamma(const uint8_t* ramp) override;
    void ClearReport() override { counted_.clear(); }
    void GetReport(uint32_t report) override { reports_.push_back({report, counted_}); }
    void WaitGpuFrame(uint64_t n) override;
    bool Lost() override { return lost_; }

private:
    struct Frame {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer upload = VK_NULL_HANDLE;  // texture uploads, run before cmd
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        Buffer ring;
        uint64_t used = 0;
        uint64_t value = 0;  // the timeline value its last submit signals
        VkSemaphore acquired = VK_NULL_HANDLE;
        Garbage garbage;
    };

    // Init, in order, each callee right after its caller
    bool CreateInstance();
    bool CreateSurface(HWND hwnd);
    bool PickDevice();
    bool CreateDevice();
    bool CreateLayouts();
    bool CreateFrames();
    void CreateQueries();
    void CreateDummies();
    void CreateSamplers();
    bool InitUi();
    static PFN_vkVoidFunction UiFunction(const char* name, void* self);
    void StartBuilds();

    // resources
    bool CreateImage(const ImageDesc& d, Image& out);
    void DestroyImage(Image& i);
    bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, Buffer& out);
    void DestroyBuffer(Buffer& b);
    void Retire(Image& i);
    void Retire(Buffer& b);
    void DestroyGarbage(Garbage& g);
    Alloc Upload(uint64_t size, uint64_t align);

    // recording
    Frame& CurrentFrame() { return frames_[frame_ % kFrames]; }
    VkCommandBuffer Cmd() { return CurrentFrame().cmd; }
    void Begin();
    void Submit(bool wait, const Presenting* p = nullptr);
    void RecycleFrame(Frame& f);
    uint64_t Completed();
    void WaitValue(uint64_t v);
    void Transition(Image& img, VkImageLayout to);
    void UploadTransition(Image& img, VkImageLayout to);
    void BeginRendering(Image* color, Image* depth);
    void EndRendering();
    void SetViewport(float x, float y, float w, float h);
    void SetScissor(const RECT& r);
    void SetFullViewport(uint32_t w, uint32_t h);
    void SetBlitTarget(Image& dst);
    void PushBindings(const Bindings& b);

    // shaders and pipelines
    uint64_t EnsureModule(std::string src, const char* entry, const char* profile);
    VkShaderModule CreateModule(const std::string& src, const char* entry, const char* profile, uint64_t hash);
    void OpenShaderCache();
    void SavePipelineCache();
    PipelineBuild PipelineOf(uint64_t vs, uint64_t gs, uint64_t ps,
                             std::function<VkPipeline(const StageModules&)> create);
    VkPipeline Finish(Build<VkPipeline>& b);
    VkPipeline CreateGraphicsPipeline(const PipelineParts& p);
    PipelineBuild EnsurePass(const PassKey& k);
    VkPipeline CreatePass(const PassKey& k, const StageModules& m);
    void DrawFullScreen(VkPipeline p, const void* constants, size_t bytes, const VkImageView views[kStages]);
    void Blit(VkImageView src, const float uvrect[4], const BlitOptions& o = {});
    void ClearImage(Image& img);

    // targets
    uint64_t SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const;
    Target* FindTarget(const Surface& s, bool depth);
    Target* EnsureTarget(const Surface& s, bool depth);
    void ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it);
    bool CreateTargetResource(Target& t);
    void ClearWhole(Image& img, bool depth);
    void ReleaseTargets();
    void UpdateTargetUsed(uint32_t data);
    bool TargetStale(uint32_t data) const;
    void UploadTarget(Target& t, const Surface& s);
    bool CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w, uint32_t h, Image& out);
    VkImageView Feedback(Target& t);
    float TargetScale() const;  // host pixels per console pixel of the bound target

    // Draw, in call order, each callee right after its caller
    bool DepthCopy(const State& s);
    bool BindTargets(const State& s);
    void EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh);
    bool BindStageTexturesAndTargets(const State& s, DrawTextures& stages);
    VkImageView BindTexture(const State& s, int stage, DrawTextures& stages);
    VkImageView BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, DrawTextures& stages);
    VkImageView BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                 DrawTextures& stages);
    bool CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key);
    void UploadTexture(Tex& tx, const TextureDesc& d, const uint8_t* p, const uint32_t* colours);
    void UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px, uint32_t pitch);
    void LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours);
    void LatchPackImage(Tex& tx);
    void CreatePackTexture(Tex& r, const texturedumper::Image& img);
    void ReleasePackTextures();
    void EnsurePixelShader(const PixelKey& pk, DrawShaders& sh);
    void BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k);
    VkPipeline EnsurePipeline(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                              const PsoKey& k, StandInDraw& stand_in);
    VkPipeline CreatePipeline(const PsoKey& k, const StageModules& m);
    VkPipeline FindStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                           const PsoKey& k, StandInDraw& out);
    PipelineBuild EnsureStandIn(const StandInKey& k);
    VkPipeline CreateStandIn(const StandInKey& k, const StageModules& m);
    bool UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                         GuestExtent size, DrawConstants& c, Bindings& b);
    void SetTextureViewsAndSamplers(const State& s, const Assembled& a, const DrawTextures& stages, Bindings& b);
    VkSampler EnsureSampler(const SamplerDesc& d);
    void SetViewportScissor(const State& s, uint32_t gw);
    void SetBlendFactorStencilRef(const State& s);
    void CaptureTextures(const State& s, const DrawTextures& stages);
    bool SetStandIn(const StandInDraw& d, const Assembled& a, const PsoKey& k);
    bool BindVertexBuffers(const Assembled& a);
    void DrawGeometry(const Assembled& a);

    // visibility tests
    uint32_t BeginCountedDraw(const State& s);
    void EndCountedDraw(uint32_t query);
    float SamplesPerPixel() const;
    void DeliverReports();

    // Clear's arguments past the state
    struct ClearArgs {
        uint32_t count;
        const uint8_t* rects;
        uint32_t flags;
        uint32_t color;
        float z;
        uint32_t stencil;
    };
    void ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<RECT>& rs);
    void ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<VkClearRect>& cr);
    // Copy's guest lists: count src_rects, dst_points 0 or one per rect
    struct CopyList {
        uint32_t count;
        uint32_t src_rects;
        uint32_t dst_points;
        float kx = 1, ky = 1;  // Copy's src_kx, src_ky
    };
    void CopyByDraw(Target& src_t, Target& dst_t, const CopyList& l);
    void CopyByRegion(Target& src_t, Target& dst_t, const CopyList& l);

    // Present, in call order, each callee right after its caller
    void FinishCapture(const Surface& front);
    void SendFrame(Target* t);
    void DetectHdr();
    void ResizeSwap();
    bool CreateSwapChain(uint32_t w, uint32_t h, bool vsync, bool hdr);
    VkPresentModeKHR PresentMode(bool vsync);
    void DestroySwapImages();
    void UploadGammaRamp();
    bool Acquire(VkSemaphore acquired, uint32_t& index);
    void DrawFrame(Target* t, uint32_t index);
    bool EnsureOutTargets();
    void DrawHdr10Frame(Target* t, Image& bb);
    void BlitFrame(Target& t);
    void RenderUi();
    void PresentImage(uint32_t index);
    void ResetFrame();
    void ReleaseOldTextures();
    void CountFps();
    void ApplySettings();

    // reading targets back
    bool Shrink(Image& src, Image& down, uint32_t w, uint32_t h, const ShrinkOptions& o);
    Image* PrepareCopySource(Target& t, Image& down);
    void CopyToBuffer(Image& src, const Buffer& b, uint32_t w, uint32_t h);
    bool ReadBack(Image& src, uint32_t w, uint32_t h, std::vector<uint8_t>& out);
    struct Late;
    void ResetLate(Late& l, const Target& t);
    void RecordLateCopy(Late& l, uint32_t slot, Image& src);

    // F3 capture: an image CapSave shrinks to w x h and writes, colour times mul
    void CapSave(Image& src, uint32_t w, uint32_t h, float mul, const char* name);
    void CapSave(Target& t, const char* name);
    bool ReadShrunk(Image& src, uint32_t w, uint32_t h, float mul, std::vector<uint8_t>& px);
    bool ReadTarget(Target& t, std::vector<uint8_t>& px, uint32_t& w, uint32_t& h);
    void CapStep(const Surface& rt);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    uint32_t family_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    bool device_ready_ = false;  // every device function loaded
    bool started_ = false;       // Init succeeded
    VkQueue queue_ = VK_NULL_HANDLE;
    Memory memory_;
    // optional features the device has
    bool aniso_ = false;
    bool wireframe_ = false;
    bool robust_ = false;
    bool custom_border_ = false;
    bool precise_ = false;  // occlusion queries count samples, not just whether any passed
    uint32_t custom_borders_ = 0;
    uint32_t custom_borders_max_ = 0;
    bool depth_linear_ = false;  // depth compares filter
    VkDeviceSize ubo_align_ = 256;
#if !defined(_WIN32)
    bool geometry_ = false;  // The device has geometry shaders, which draw the points.
    bool lod_bias_ = true;   // The device's samplers take a mip bias.
#endif

    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;

    Frame frames_[kFrames];
    uint64_t frame_ = 0;
    VkSemaphore timeline_ = VK_NULL_HANDLE;
    uint64_t value_ = 0;  // the last value a submit signals
    std::atomic<bool> lost_{false};
    std::atomic<uint64_t> present_value_[kFrames + 1] = {};  // by presents_, for WaitGpuFrame

    // the open render pass instance
    bool rendering_ = false;
    Image* open_color_ = nullptr;
    Image* open_depth_ = nullptr;
    bool attachments_written_ = false;  // an instance ended since the last barrier over attachment writes

    bool colorspace_ext_ = false;  // the instance can ask swap chains for HDR10
    // Windows HDR on the window's display: the swap chain is HDR10, SDR encoded as Windows shows it, rather than left
    // to the driver, whose SDR shows darker than Direct3D's
#ifdef _WIN32
    ComPtr<IDXGIFactory4> factory_;
    HMONITOR hdr_mon_ = nullptr;
#endif
    bool hdr_display_ = false;
    bool hdr_want_ = false;  // the swap chain was made for a display with Windows HDR on
    bool hdr_out_ = false;   // the swap chain is HDR10
    float paper_nits_ = kDefaultPaperNits;
    Image out_[2];  // the frame and the panel, each drawn alone before they go out together

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    std::vector<Image> swap_images_;
    std::vector<VkSemaphore> rendered_;  // per swap chain image, waited by its present
    uint32_t bb_w_ = 0;
    uint32_t bb_h_ = 0;
#if !defined(_WIN32)
    // The window's size when the swap chain was made.
    uint32_t window_w_ = 0;
    uint32_t window_h_ = 0;
#endif
    bool vsync_ = true;
    bool swap_stale_ = false;  // out of date or suboptimal: made again at the next present
    bool minimized_ = false;
    VkDescriptorPool ui_pool_ = VK_NULL_HANDLE;
    bool ui_ready_ = false;

    // a stage without a texture reads zero from one of its kind
    Image dummy_[4];  // by TexKind, none as 2D
    VkSampler linear_ = VK_NULL_HANDLE;
    VkSampler point_ = VK_NULL_HANDLE;
    Image lut_;
    uint8_t ramp_[768] = {};
    bool ramp_dirty_ = false;
    bool gamma_ = false;

    std::unique_ptr<BuildThreads> builds_;
    std::unordered_map<uint64_t, uint64_t> shader_src_;  // vertex and pixel program keys to source hash
    std::unordered_map<uint64_t, ModuleBuild> modules_;  // by source hash
    std::unordered_map<uint64_t, PipelineBuild> pipelines_;
    std::unordered_map<uint64_t, PipelineBuild> pass_pipelines_;
    std::map<StandInKey, PipelineBuild> stand_ins_;
    uint64_t stand_in_vs_hash_ = 0;
    std::map<StandInPixelKey, uint64_t> stand_in_ps_hashes_;
    std::unordered_map<uint64_t, VkSampler> samplers_;

    // the disk cache, empty and null with XBE_NO_SHADER_CACHE
    fs::path cache_dir_;
    uint64_t spirv_seed_ = 0;  // the hash of SpirvCompilerId, part of the key of each module on disk
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    size_t pipeline_bytes_ = 0;  // the size of the pipeline cache data as last read or written
    std::atomic<uint64_t> new_pipelines_{0};  // pipelines made since the cache was last written
    // The last write of pipeline.bin failed. The next try comes with the next new pipeline or at exit, not each frame.
    std::atomic<bool> pipeline_write_failed_{false};
    std::atomic<std::chrono::steady_clock::time_point> last_pipeline_{};
    // since the start, for the log line of each write
    std::atomic<uint64_t> spirv_compiled_{0};
    std::atomic<uint64_t> spirv_read_{0};
    std::atomic<uint64_t> pipelines_made_{0};
    std::atomic<uint64_t> spirv_us_{0};
    std::atomic<uint64_t> pipeline_us_{0};
    uint64_t perf_compiled_ = 0;

    std::unordered_map<uint64_t, Target> targets_;
    std::unordered_map<uint32_t, uint64_t> target_used_;  // target address to the frame it was last used
    std::array<UsedTarget, 4> recent_used_{};
    uint32_t recent_used_next_ = 0;
    std::unordered_map<uint64_t, Tex> textures_;  // by data address, a P8 texture's with its palette's above
    std::unordered_map<uint64_t, Tex> pack_textures_;  // texture pack images by key, kept for the run
    Target* bound_rt_ = nullptr;
    Target* bound_ds_ = nullptr;
    Target* draw_rt_ = nullptr;  // the draw's targets, the bound ones go when a texture's target is made again
    Target* draw_ds_ = nullptr;
    uint32_t guest_w_ = 640;
    uint32_t guest_h_ = 480;
    float scale_ = 1.0f;
    float widen_ = 1.0f;  // app::AspectWiden() as the targets were made for it

    // surfaces locked without a wait: copies in flight, the newest finished one goes to guest memory
    struct Late {
        Buffer rb[kFrames];
        uint64_t value[kFrames] = {};
        uint64_t frame[kFrames] = {};
        uint64_t delivered = 0;
        Image down;
        uint32_t gw = 0;
        uint32_t gh = 0;
        uint32_t next = 0;
    };
    std::unordered_map<uint32_t, Late> late_;
    std::mutex late_lock_;                    // DeliverLate runs on the title's thread
    std::atomic<uint64_t> presents_seen_{0};  // presents_ for DeliverLate

    // visibility tests: an occlusion query per counted draw, summed into report memory once the GPU is done
    struct Query {
        uint32_t index;
        float samples_per_pixel;  // host samples one console pixel covers
    };
    struct Report {
        uint32_t va;
        std::vector<Query> queries;
    };
    VkQueryPool query_pool_ = VK_NULL_HANDLE;
    std::vector<uint64_t> query_value_ = std::vector<uint64_t>(kQueries);  // the submit that last ran each
    uint32_t query_next_ = 0;
    std::vector<Query> counted_;  // since the last ClearReport
    std::deque<Report> reports_;

    CaptureLog cap_;
    // a texture a captured draw read, by its textures_ key: saved as the frame ends
    struct CapTex {
        uint64_t key;
        uint32_t data;
        uint32_t w;
        uint32_t h;
    };
    std::vector<CapTex> cap_tex_;
    bool present_capture_pending_ = false;

    Assembled asm_;  // kept between draws for its buffers
    DrawBinds binds_;
    // the constants last uploaded in this command buffer, reused while a draw's are the same; cpu null after a submit
    decltype(State::vsc) last_vsc_{};
    Alloc last_vsc_at_{};
    DrawConstants last_dc_{};
    Alloc last_dc_at_{};
    uint64_t presents_ = 0;
    double fps_ = 0;
    std::chrono::steady_clock::time_point fps_t_ = std::chrono::steady_clock::now();
    uint64_t fps_n_ = 0;
};

bool VulkanBackend::Init(uint32_t width, uint32_t height) {
    g_reversed_depth = true;
    guest_w_ = width;
    guest_h_ = height;
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!LoadVulkan()) {
#ifdef _WIN32
        LOGE("vulkan: vulkan-1.dll not found");
#else
        LOGE("vulkan: SDL has no Vulkan library loaded");
#endif
        return false;
    }
    if (!CreateInstance() || !CreateSurface(hwnd) || !PickDevice() || !CreateDevice()) return false;
    memory_.Init(physical_, device_);
    OpenShaderCache();
    if (!CreateLayouts() || !CreateFrames()) return false;
    // a minimized window gets its swap chain once it is back
    RECT rc;
    GetClientRect(hwnd, &rc);
    uint32_t w = uint32_t(std::max<LONG>(rc.right - rc.left, 1));
    uint32_t h = uint32_t(std::max<LONG>(rc.bottom - rc.top, 1));
    DetectHdr();
#ifdef _WIN32
    app::SetHdr({false, hdr_display_, 0, "the hdr setting needs the Direct3D 12 renderer"});
    if (app::Get().hdr != app::HdrMode::Off) {
        LOGR("vulkan: hdr = %s has no effect: the hdr setting needs the Direct3D 12 renderer",
             app::kHdrNames[uint32_t(app::Get().hdr)]);
    }
#else
    if (app::Get().hdr != app::HdrMode::Off) {
        LOGR("vulkan: hdr = %s has no effect: %s", app::kHdrNames[uint32_t(app::Get().hdr)], app::Hdr().why);
    }
#endif
    if (!CreateSwapChain(w, h, app::Get().vsync, hdr_display_) && !minimized_) return false;
    Begin();
    CreateQueries();
    CreateDummies();
    CreateSamplers();
    if (!InitUi()) return false;
    scale_ = app::RenderScale(guest_h_);
    widen_ = app::AspectWiden();
    texturedumper::Update();
    StartBuilds();
    LOGR("vulkan: %ux%u guest, %ux%u window, render scale %.3f", width, height, bb_w_, bb_h_, scale_);
    started_ = true;
    g_started++;
    return true;
}

// another renderer may take the window next: the GPU finishes, the swap chain and the surface go
VulkanBackend::~VulkanBackend() {
    if (started_) g_started--;
    builds_.reset();
    if (device_ && device_ready_) {
        vkDeviceWaitIdle(device_);
        if (ui_ready_) {
            std::lock_guard lock(app::UiLock());
            ImGui_ImplVulkan_Shutdown();
        }
        DestroySwapImages();
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        for (auto& [key, t] : targets_) {
            DestroyImage(t.img);
            DestroyImage(t.fb);
        }
        for (auto& [key, tx] : textures_) DestroyImage(tx.img);
        for (auto& [key, tx] : pack_textures_) DestroyImage(tx.img);
        for (auto& [data, l] : late_) {
            for (Buffer& b : l.rb) DestroyBuffer(b);
            DestroyImage(l.down);
        }
        for (Frame& f : frames_) {
            DestroyGarbage(f.garbage);
            DestroyBuffer(f.ring);
            vkDestroyCommandPool(device_, f.pool, nullptr);
            vkDestroySemaphore(device_, f.acquired, nullptr);
        }
        vkDestroySemaphore(device_, timeline_, nullptr);
        vkDestroyQueryPool(device_, query_pool_, nullptr);
        if (new_pipelines_) SavePipelineCache();
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
        for (auto& [h, p] : pipelines_) vkDestroyPipeline(device_, p->ResultOrNull(), nullptr);
        for (auto& [h, p] : pass_pipelines_) vkDestroyPipeline(device_, p->ResultOrNull(), nullptr);
        for (auto& [k, p] : stand_ins_) vkDestroyPipeline(device_, p->ResultOrNull(), nullptr);
        for (auto& [h, m] : modules_) vkDestroyShaderModule(device_, m->ResultOrNull(), nullptr);
        for (auto& [h, s] : samplers_) vkDestroySampler(device_, s, nullptr);
        vkDestroySampler(device_, linear_, nullptr);
        vkDestroySampler(device_, point_, nullptr);
        for (Image& d : dummy_) DestroyImage(d);
        DestroyImage(lut_);
        for (Image& i : out_) DestroyImage(i);
        vkDestroyDescriptorPool(device_, ui_pool_, nullptr);
        vkDestroyPipelineLayout(device_, layout_, nullptr);
        vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
        memory_.Release();
    }
    if (device_ && vkDestroyDevice) vkDestroyDevice(device_, nullptr);
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

bool VulkanBackend::CreateInstance() {
    uint32_t version = 0;
    vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        LOGE("vulkan: version %u.%u, 1.3 is needed", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
        return false;
    }
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = app::kGame.log;
    ai.apiVersion = VK_API_VERSION_1_3;
#ifdef _WIN32
    std::vector<const char*> extensions = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#else
    uint32_t sdl_count = 0;
    const char* const* sdl_names = SDL_Vulkan_GetInstanceExtensions(&sdl_count);
    if (!sdl_names) {
        LOGE("vulkan: SDL names no surface extensions: %s", SDL_GetError());
        return false;
    }
    std::vector<const char*> extensions(sdl_names, sdl_names + sdl_count);
#endif
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> available(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, available.data());
    colorspace_ext_ = HasExtension(available, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    if (colorspace_ext_) extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &ai;
#if defined(__APPLE__)
    // MoltenVK implements a subset of Vulkan, and the loader lists such a driver only when it is asked to.
    if (HasExtension(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        auto named = [](const char* e) { return !std::strcmp(e, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME); };
        if (std::none_of(extensions.begin(), extensions.end(), named)) {
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        }
        ci.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
#endif
    ci.enabledExtensionCount = uint32_t(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    if (vkCreateInstance(&ci, nullptr, &instance_) != VK_SUCCESS) {
        instance_ = VK_NULL_HANDLE;
        LOGE("vulkan: no instance");
        return false;
    }
    LoadInstanceFunctions(instance_);
    return true;
}

bool VulkanBackend::CreateSurface(HWND hwnd) {
#ifdef _WIN32
    VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    si.hinstance = GetModuleHandleW(nullptr);
    si.hwnd = hwnd;
    if (vkCreateWin32SurfaceKHR(instance_, &si, nullptr, &surface_) != VK_SUCCESS) {
        surface_ = VK_NULL_HANDLE;
        LOGE("vulkan: no surface for the window");
        return false;
    }
    return true;
#else
    // macOS lets only the main thread make the window's Metal layer, and the renderer starts on a thread of its own.
    struct Call {
        SDL_Window* window;
        VkInstance instance;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        std::string error;
    } call{static_cast<SDL_Window*>(hwnd), instance_};
    auto make = [](void* p) {
        auto* c = static_cast<Call*>(p);
        if (!SDL_Vulkan_CreateSurface(c->window, c->instance, nullptr, &c->surface)) {
            c->surface = VK_NULL_HANDLE;
            c->error = SDL_GetError();
        }
    };
    if (!SDL_RunOnMainThread(make, &call, true)) call.error = SDL_GetError();
    surface_ = call.surface;
    if (!surface_) LOGE("vulkan: no surface for the window: %s", call.error.c_str());
    return surface_ != VK_NULL_HANDLE;
#endif
}

// a graphics queue family that presents to the surface, -1 without one
int PresentingFamily(VkPhysicalDevice pd, VkSurfaceKHR surface) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, families.data());
    for (uint32_t i = 0; i < n; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present);
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) return int(i);
    }
    return -1;
}

// what the renderer cannot draw without: Vulkan 1.3's dynamic rendering, synchronization 2 and timeline semaphores,
// BC textures, geometry shaders for points, push descriptors, a swap chain and a sampled, stencilled float depth
bool Usable(VkPhysicalDevice pd, const VkPhysicalDeviceProperties& p) {
    if (p.apiVersion < VK_API_VERSION_1_3) return false;
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> ext(n);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, ext.data());
    bool swapchain = HasExtension(ext, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (!swapchain || !HasExtension(ext, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) return false;
    constexpr VkFormatFeatureFlags depth_need =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(pd, kDepthVk, &fp);
    if ((fp.optimalTilingFeatures & depth_need) != depth_need) return false;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(pd, &f);
#ifdef _WIN32
    return f.features.textureCompressionBC && f.features.geometryShader && f12.timelineSemaphore &&
           f13.dynamicRendering && f13.synchronization2;
#else
    // Metal has no geometry shaders, so a device without them is used and its point draws are left out.
    return f.features.textureCompressionBC && f12.timelineSemaphore && f13.dynamicRendering && f13.synchronization2;
#endif
}

// the dedicated GPU first on hybrid laptops, as Direct3D asks for the high performance one
int DeviceRank(VkPhysicalDeviceType t) {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 2;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 1;
        default: return 0;
    }
}

bool VulkanBackend::PickDevice() {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    vkEnumeratePhysicalDevices(instance_, &n, devices.data());
    int best_rank = -1;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        int family = PresentingFamily(pd, surface_);
        bool usable = family >= 0 && Usable(pd, p);
        LOGR("Vulkan device: %s, Vulkan %u.%u%s", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
             VK_API_VERSION_MINOR(p.apiVersion), usable ? "" : ", lacks what the renderer needs");
        if (!usable || DeviceRank(p.deviceType) <= best_rank) continue;
        best_rank = DeviceRank(p.deviceType);
        physical_ = pd;
        props_ = p;
        family_ = uint32_t(family);
    }
    if (!physical_) {
        LOGE("vulkan: no device with Vulkan 1.3, push descriptors, geometry shaders and BC textures");
        return false;
    }
    LOGR("Vulkan adapter: %s, driver %08X", props_.deviceName, props_.driverVersion);
    ubo_align_ = std::max<VkDeviceSize>(props_.limits.minUniformBufferOffsetAlignment, 16);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(physical_, kDepthVk, &fp);
    depth_linear_ = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return true;
}

bool VulkanBackend::CreateDevice() {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> ext(n);
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, ext.data());
    // Direct3D's border colours are any colour: the extension where the device has it
    bool has_border = HasExtension(ext, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 has{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (has_border) has.pNext = &border;
#if defined(__APPLE__)
    // MoltenVK wants its subset extension enabled, and the extension's features tell what Metal cannot do.
    bool has_subset = HasExtension(ext, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
    VkPhysicalDevicePortabilitySubsetFeaturesKHR subset{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR};
    if (has_subset) {
        subset.pNext = has.pNext;
        has.pNext = &subset;
    }
#endif
    vkGetPhysicalDeviceFeatures2(physical_, &has);
    custom_border_ = has_border && border.customBorderColors && border.customBorderColorWithoutFormat;
    if (custom_border_) {
        VkPhysicalDeviceCustomBorderColorPropertiesEXT bp{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &bp};
        vkGetPhysicalDeviceProperties2(physical_, &p2);
        custom_borders_max_ = bp.maxCustomBorderColorSamplers;
    }
    aniso_ = has.features.samplerAnisotropy;
    wireframe_ = has.features.fillModeNonSolid;
    robust_ = has.features.robustBufferAccess;
    precise_ = has.features.occlusionQueryPrecise;

    std::vector<const char*> names = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    if (custom_border_) names.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    VkPhysicalDeviceCustomBorderColorFeaturesEXT want_border{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    want_border.customBorderColors = want_border.customBorderColorWithoutFormat = VK_TRUE;
    CoreFeatures want;
    want.f13.dynamicRendering = want.f13.synchronization2 = VK_TRUE;
    want.f12.timelineSemaphore = VK_TRUE;
    if (custom_border_) want.f13.pNext = &want_border;
#if defined(__APPLE__)
    if (has_subset) {
        names.push_back(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
        lod_bias_ = subset.samplerMipLodBias;
        subset.pNext = want.f13.pNext;
        want.f13.pNext = &subset;
    }
#endif
    VkPhysicalDeviceFeatures& f = want.f.features;
    f.textureCompressionBC = VK_TRUE;
#ifdef _WIN32
    f.geometryShader = VK_TRUE;
#else
    geometry_ = has.features.geometryShader;
    f.geometryShader = geometry_;
#endif
    f.samplerAnisotropy = aniso_;
    f.fillModeNonSolid = wireframe_;
    // vertices past a buffer's end read zero, as Direct3D's do
    f.robustBufferAccess = robust_;
    f.occlusionQueryPrecise = precise_;

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = family_;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want.f};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = uint32_t(names.size());
    di.ppEnabledExtensionNames = names.data();
    if (vkCreateDevice(physical_, &di, nullptr, &device_) != VK_SUCCESS) {
        device_ = VK_NULL_HANDLE;
        LOGE("vulkan: no device");
        return false;
    }
    if (const char* missing = LoadDeviceFunctions(device_)) {
        LOGE("vulkan: the driver lacks %s", missing);
        return false;
    }
    device_ready_ = true;
    vkGetDeviceQueue(device_, family_, 0, &queue_);
    LOGR("Vulkan features: anisotropy %d, wireframe %d, robust buffers %d, border colours %d, depth filter %d, "
         "precise queries %d", aniso_, wireframe_, robust_, custom_border_, depth_linear_, precise_);
#if !defined(_WIN32)
    LOGR("Vulkan features: geometry shaders %d, sampler mip bias %d", geometry_, lod_bias_);
#endif
    return true;
}

// one push descriptor set: the constants at b0 and b1, the views and the samplers at their shifted bindings, and the
// constants and vertices that only a stand-in reads
bool VulkanBackend::CreateLayouts() {
    constexpr VkShaderStageFlags all = VK_SHADER_STAGE_ALL_GRAPHICS;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (uint32_t i : {0u, 1u, kStandInConstantsBinding})
        b.push_back({i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, all, nullptr});
    for (uint32_t i = 0; i < kStages; i++) {
        b.push_back({kSpirvTextureBinding + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, all, nullptr});
        b.push_back({kSpirvSamplerBinding + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, all, nullptr});
    }
    b.push_back({kStandInVertexBinding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr});
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    si.bindingCount = uint32_t(b.size());
    si.pBindings = b.data();
    if (vkCreateDescriptorSetLayout(device_, &si, nullptr, &set_layout_) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout_;
    return vkCreatePipelineLayout(device_, &li, nullptr, &layout_) == VK_SUCCESS;
}

bool VulkanBackend::CreateFrames() {
    for (Frame& f : frames_) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = family_;
        if (vkCreateCommandPool(device_, &pi, nullptr, &f.pool) != VK_SUCCESS) return false;
        VkCommandBuffer cbs[2];
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = f.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        if (vkAllocateCommandBuffers(device_, &ai, cbs) != VK_SUCCESS) return false;
        f.upload = cbs[0];
        f.cmd = cbs[1];
        if (!CreateBuffer(kUploadSize, kRingUsage, kHostWrite, f.ring)) return false;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (vkCreateSemaphore(device_, &si, nullptr, &f.acquired) != VK_SUCCESS) return false;
    }
    VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
    return vkCreateSemaphore(device_, &si, nullptr, &timeline_) == VK_SUCCESS;
}

// without one visibility tests stay pending, as they do on a renderer that has none
void VulkanBackend::CreateQueries() {
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_OCCLUSION;
    qi.queryCount = kQueries;
    if (vkCreateQueryPool(device_, &qi, nullptr, &query_pool_) == VK_SUCCESS) return;
    query_pool_ = VK_NULL_HANDLE;
    LOGE("vulkan: no occlusion queries, visibility tests stay pending");
}

// zero filled stand ins for missing stages, and the gamma lookup, cleared until the first ramp
void VulkanBackend::CreateDummies() {
    ImageDesc d2{VK_FORMAT_B8G8R8A8_UNORM, 1, 1, kTextureUsage};
    ImageDesc d3 = d2;
    d3.depth = 2;
    ImageDesc cube = d2;
    cube.cube = true;
    ImageDesc lut{VK_FORMAT_B8G8R8A8_UNORM, 256, 1, kTextureUsage};
    CreateImage(d2, dummy_[kTexNone]);
    CreateImage(d2, dummy_[kTex2D]);
    CreateImage(d3, dummy_[kTex3D]);
    CreateImage(cube, dummy_[kTexCube]);
    CreateImage(lut, lut_);
    VkClearColorValue zero{};
    VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    for (Image* img : {&dummy_[0], &dummy_[1], &dummy_[2], &dummy_[3], &lut_}) {
        if (!img->image) continue;
        UploadTransition(*img, kCopyDest);
        vkCmdClearColorImage(CurrentFrame().upload, img->image, kCopyDest, &zero, 1, &all);
        UploadTransition(*img, kReadOnly);
    }
}

// the full screen passes' clamp samplers: linear at slot 0, point after
void VulkanBackend::CreateSamplers() {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    vkCreateSampler(device_, &si, nullptr, &linear_);
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    vkCreateSampler(device_, &si, nullptr, &point_);
}

// Vulkan 1.3 names the KHR dynamic rendering functions ImGui asks for without their suffix
PFN_vkVoidFunction VulkanBackend::UiFunction(const char* name, void* self) {
    auto* b = static_cast<VulkanBackend*>(self);
    PFN_vkVoidFunction f = vkGetDeviceProcAddr(b->device_, name);
    if (!f) f = vkGetInstanceProcAddr(b->instance_, name);
    std::string_view n(name);
    if (!f && n.ends_with("KHR")) f = vkGetDeviceProcAddr(b->device_, std::string(n.substr(0, n.size() - 3)).c_str());
    return f;
}

bool VulkanBackend::InitUi() {
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pi.maxSets = 8;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(device_, &pi, nullptr, &ui_pool_) != VK_SUCCESS) return false;
    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance = instance_;
    ii.PhysicalDevice = physical_;
    ii.Device = device_;
    ii.QueueFamily = family_;
    ii.Queue = queue_;
    ii.DescriptorPool = ui_pool_;
    ii.MinImageCount = 2;
    ii.ImageCount = kFrames;
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.PipelineCache = pipeline_cache_;
    ii.UseDynamicRendering = true;
    ii.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &kSwapFormat;
    std::lock_guard lock(app::UiLock());
#ifdef _WIN32
    if (!ImGui_ImplVulkan_LoadFunctions(UiFunction, this) || !ImGui_ImplVulkan_Init(&ii)) {
#else
    // The ImGui release whose SDL backend builds with SDL 3.4 also takes the instance's Vulkan version.
    ii.ApiVersion = VK_API_VERSION_1_3;
    if (!ImGui_ImplVulkan_LoadFunctions(ii.ApiVersion, UiFunction, this) || !ImGui_ImplVulkan_Init(&ii)) {
#endif
        LOGE("vulkan: the overlay could not be set up");
        return false;
    }
    ui_ready_ = true;
    return true;
}

void VulkanBackend::StartBuilds() {
    auto t = PerfClock::now();
    unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
    builds_ = std::make_unique<BuildThreads>(threads);
    std::vector<StandInKey> stand_ins = CommonStandIns();
    PipelineBuild opaque = EnsureStandIn(stand_ins.front());
    for (auto& [hash, shader] : modules_) builds_->Add(shader);
    builds_->Add(opaque);
    constexpr VkColorComponentFlags alpha = VK_COLOR_COMPONENT_A_BIT;
    std::vector<PassKey> passes = {{kBlitHlsl, "vs", "psmain", Vk(kBgra)},
                                   {kBlitHlsl, "vs", "psmain", Vk(kBgra), true},
                                   {kDepthHlsl, "vs", "psmain", VK_FORMAT_UNDEFINED},
                                   {kClearHlsl, "vs", "psmain", Vk(kBgra), false, kAllChannels & ~alpha},
                                   {kClearHlsl, "vs", "psmain", Vk(kBgra), false, alpha}};
    if (hdr_out_) passes.push_back({kSdrHdr10Hlsl, "vs", "psmain", Vk(kHdr10Format)});
    for (const PassKey& k : passes) builds_->Add(EnsurePass(k));
    auto left = std::make_shared<std::atomic<size_t>>(stand_ins.size());
    for (const StandInKey& k : stand_ins) {
        builds_->Add([b = EnsureStandIn(k), left, count = stand_ins.size(), t] {
            b->Get();
            if (--*left == 0) LOGR("vulkan: %zu stand-in pipelines built in %.0f ms", count, PerfMs(t));
        });
    }
    opaque->Wait();
    LOGR("vulkan: waited %.0f ms for the first stand-in pipeline, %u build threads", PerfMs(t), threads);
}

bool VulkanBackend::CreateImage(const ImageDesc& d, Image& out) {
    out = {};
    bool depth = d.format == kDepthVk;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = d.cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = d.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = d.format;
    ci.extent = {d.w, d.h, d.depth};
    ci.mipLevels = d.levels;
    ci.arrayLayers = d.cube ? 6 : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = d.usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ci, nullptr, &out.image) != VK_SUCCESS) {
        out.image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device_, out.image, &req);
    bool bound = memory_.Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, out.mem) &&
                 vkBindImageMemory(device_, out.image, out.mem.memory, out.mem.offset) == VK_SUCCESS;
    out.format = d.format;
    out.aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    out.w = d.w;
    out.h = d.h;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = out.image;
    vi.viewType = d.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    if (d.cube) vi.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    vi.format = d.format;
    VkImageAspectFlags read = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange = {read, 0, d.levels, 0, ci.arrayLayers};
    bool viewed = bound && vkCreateImageView(device_, &vi, nullptr, &out.view) == VK_SUCCESS;
    if (viewed && depth) {
        vi.subresourceRange.aspectMask = out.aspect;
        viewed = vkCreateImageView(device_, &vi, nullptr, &out.attach) == VK_SUCCESS;
    }
    if (!viewed) {
        DestroyImage(out);
        return false;
    }
    return true;
}

void VulkanBackend::DestroyImage(Image& i) {
    if (i.view) vkDestroyImageView(device_, i.view, nullptr);
    if (i.attach) vkDestroyImageView(device_, i.attach, nullptr);
    if (i.image) vkDestroyImage(device_, i.image, nullptr);
    memory_.Free(i.mem);
    i = {};
}

// host memory that reads back prefers the CPU's cache
bool VulkanBackend::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want,
                                 Buffer& out) {
    out = {};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(size, 4);
    bi.usage = usage;
    if (vkCreateBuffer(device_, &bi, nullptr, &out.buffer) != VK_SUCCESS) {
        out.buffer = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device_, out.buffer, &req);
    constexpr VkMemoryPropertyFlags cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    bool allocated = memory_.Allocate(req, want, true, out.mem) ||
                     ((want & cached) && memory_.Allocate(req, want & ~cached, true, out.mem));
    if (!allocated || vkBindBufferMemory(device_, out.buffer, out.mem.memory, out.mem.offset) != VK_SUCCESS) {
        DestroyBuffer(out);
        return false;
    }
    return true;
}

void VulkanBackend::DestroyBuffer(Buffer& b) {
    if (b.buffer) vkDestroyBuffer(device_, b.buffer, nullptr);
    memory_.Free(b.mem);
    b = {};
}

// freed once the GPU is past the frame that may still use it; an instance drawing to it ends first, as the Image
// that held it may hold another next
void VulkanBackend::Retire(Image& i) {
    if (open_color_ == &i || open_depth_ == &i) EndRendering();
    if (i.image) CurrentFrame().garbage.images.push_back(i);
    i = {};
}

void VulkanBackend::Retire(Buffer& b) {
    if (b.buffer) CurrentFrame().garbage.buffers.push_back(b);
    b = {};
}

void VulkanBackend::DestroyGarbage(Garbage& g) {
    for (Image& i : g.images) DestroyImage(i);
    for (Buffer& b : g.buffers) DestroyBuffer(b);
    for (VkSampler s : g.samplers) vkDestroySampler(device_, s, nullptr);
    g = {};
}

Alloc VulkanBackend::Upload(uint64_t size, uint64_t align) {
    g_perf.upload += size;
    Frame& f = CurrentFrame();
    uint64_t o = (f.used + align - 1) & ~(align - 1);
    if (o + size <= kUploadSize) {
        f.used = o + size;
        return {f.ring.buffer, o, f.ring.mem.map + o};
    }
    // too big for the ring: a buffer of its own, released with the frame
    g_perf.overflow++;
    Buffer b;
    if (!CreateBuffer(size, kRingUsage, kHostWrite, b)) {
        LOGE("vulkan: no %llu byte upload buffer", (unsigned long long)size);
        return {VK_NULL_HANDLE, 0, nullptr};
    }
    f.garbage.buffers.push_back(b);
    return {b.buffer, 0, b.mem.map};
}

void VulkanBackend::Begin() {
    binds_ = {};
    last_vsc_at_ = {};
    last_dc_at_ = {};
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(CurrentFrame().upload, &bi);
    vkBeginCommandBuffer(CurrentFrame().cmd, &bi);
}

// the uploads, then the frame's commands; p: the frame goes to the swap chain image it acquired
void VulkanBackend::Submit(bool wait, const Presenting* p) {
    EndRendering();
    Frame& f = CurrentFrame();
    vkEndCommandBuffer(f.upload);
    vkEndCommandBuffer(f.cmd);
    VkCommandBufferSubmitInfo cbs[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, f.upload, 0},
                                        {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, f.cmd, 0}};
    VkSemaphoreSubmitInfo signals[2] = {};
    signals[0] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, timeline_, ++value_,
                  VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    VkSemaphoreSubmitInfo acquired{};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 2;
    si.pCommandBufferInfos = cbs;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = signals;
    if (p) {
        acquired = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, p->acquired, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0};
        signals[1] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, p->rendered, 0,
                      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &acquired;
        si.signalSemaphoreInfoCount = 2;
    }
    VkResult r = vkQueueSubmit2(queue_, 1, &si, VK_NULL_HANDLE);
    if (r != VK_SUCCESS && !lost_.exchange(true)) LOGE("vulkan: submit failed (%d), the GPU is lost", int(r));
    f.value = value_;
    if (!wait) return;
    WaitValue(value_);
    RecycleFrame(f);
}

void VulkanBackend::RecycleFrame(Frame& f) {
    vkResetCommandPool(device_, f.pool, 0);
    DestroyGarbage(f.garbage);
    f.used = 0;
    Begin();
}

uint64_t VulkanBackend::Completed() {
    uint64_t v = 0;
    vkGetSemaphoreCounterValue(device_, timeline_, &v);
    return v;
}

// after a lost GPU nothing it was given finishes
void VulkanBackend::WaitValue(uint64_t v) {
    if (lost_ || v <= Completed()) return;
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &timeline_;
    wi.pValues = &v;
    if (vkWaitSemaphores(device_, &wi, UINT64_MAX) == VK_ERROR_DEVICE_LOST) lost_ = true;
}

// barriers stop the open render pass instance
void VulkanBackend::Transition(Image& img, VkImageLayout to) {
    if (img.layout == to || !img.image) return;
    EndRendering();
    bool depth = img.aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
    Use src = UseOf(img.layout, depth);
    Use dst = UseOf(to, depth);
    // presenting waits on the submit's semaphore, nothing in the queue after it
    if (to == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) dst = {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src.stage;
    b.srcAccessMask = src.access;
    b.dstStageMask = dst.stage;
    b.dstAccessMask = dst.access;
    b.oldLayout = img.layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {img.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(Cmd(), &di);
    img.layout = to;
}

// on the upload commands, which run before the frame's: only images the frame reads, which end up readable
void VulkanBackend::UploadTransition(Image& img, VkImageLayout to) {
    Use src = UseOf(img.layout, false);
    Use dst = UseOf(to, false);
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src.stage;
    b.srcAccessMask = src.access;
    b.dstStageMask = dst.stage;
    b.dstAccessMask = dst.access;
    b.oldLayout = img.layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {img.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(CurrentFrame().upload, &di);
    img.layout = to;
}

// the instance stays open while the draws keep these targets; a new one waits for the attachment writes before it
void VulkanBackend::BeginRendering(Image* color, Image* depth) {
    if (rendering_ && open_color_ == color && open_depth_ == depth) return;
    EndRendering();
    if (color) Transition(*color, kAttachment);
    if (depth) Transition(*depth, kAttachment);
    if (attachments_written_) {
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                            VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mb.dstAccessMask = mb.srcAccessMask | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(Cmd(), &di);
        attachments_written_ = false;
    }
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    for (VkRenderingAttachmentInfo* a : {&ca, &da}) {
        a->imageLayout = kAttachment;
        a->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    const Image* sized = color ? color : depth;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {sized->w, sized->h}};
    ri.layerCount = 1;
    if (color) {
        ca.imageView = color->view;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
    }
    if (depth) {
        da.imageView = depth->attach;
        ri.pDepthAttachment = &da;
        ri.pStencilAttachment = &da;
    }
    vkCmdBeginRendering(Cmd(), &ri);
    rendering_ = true;
    open_color_ = color;
    open_depth_ = depth;
}

void VulkanBackend::EndRendering() {
    if (!rendering_) return;
    vkCmdEndRendering(Cmd());
    rendering_ = false;
    open_color_ = open_depth_ = nullptr;
    attachments_written_ = true;
}

// y flipped: Vulkan's clip space points down, Direct3D's up
void VulkanBackend::SetViewport(float x, float y, float w, float h) {
    VkViewport vp{x, y + h, w, -h, 0, 1};
    vkCmdSetViewport(Cmd(), 0, 1, &vp);
    binds_.rasterizer = false;
}

void VulkanBackend::SetScissor(const RECT& r) {
    VkRect2D s = Rect(r);
    vkCmdSetScissor(Cmd(), 0, 1, &s);
    binds_.rasterizer = false;
}

void VulkanBackend::SetFullViewport(uint32_t w, uint32_t h) {
    SetViewport(0, 0, float(w), float(h));
    SetScissor({0, 0, LONG(w), LONG(h)});
}

// dst alone as the open target for a Blit, over all of it
void VulkanBackend::SetBlitTarget(Image& dst) {
    BeginRendering(&dst, nullptr);
    SetFullViewport(dst.w, dst.h);
}

// Views left null read zero, samplers left null filter by point. The pushed set keeps a binding until it is written
// again, so only the constants, the views and the samplers that differ from the last push are written.
void VulkanBackend::PushBindings(const Bindings& b) {
    Bindings now = b;
    VkDescriptorImageInfo views[kStages];
    VkDescriptorImageInfo samplers[kStages];
    for (uint32_t i = 0; i < kStages; i++) {
        if (!now.views[i]) now.views[i] = dummy_[kTex2D].view;
        if (!now.samplers[i]) now.samplers[i] = point_;
        views[i] = {VK_NULL_HANDLE, now.views[i], kReadOnly};
        samplers[i] = {now.samplers[i], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    }
    const Bindings& was = binds_.bindings;
    VkWriteDescriptorSet w[4] = {};
    uint32_t n = 0;
    for (uint32_t i = 0; i < 2; i++) {
        if (binds_.pushed && !std::memcmp(&now.cb[i], &was.cb[i], sizeof(now.cb[i]))) continue;
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstBinding = i;
        w[n].descriptorCount = 1;
        w[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[n].pBufferInfo = &now.cb[i];
        n++;
    }
    // one write each fills the four consecutive bindings
    if (!binds_.pushed || std::memcmp(now.views, was.views, sizeof(now.views))) {
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstBinding = kSpirvTextureBinding;
        w[n].descriptorCount = kStages;
        w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[n].pImageInfo = views;
        n++;
    }
    if (!binds_.pushed || std::memcmp(now.samplers, was.samplers, sizeof(now.samplers))) {
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[n].dstBinding = kSpirvSamplerBinding;
        w[n].descriptorCount = kStages;
        w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        w[n].pImageInfo = samplers;
        n++;
    }
    if (n) vkCmdPushDescriptorSetKHR(Cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, n, w);
    binds_.pushed = true;
    binds_.bindings = now;
}

uint64_t VulkanBackend::EnsureModule(std::string src, const char* entry, const char* profile) {
    // one source can hold several entry points
    uint64_t profile_seed = Hash(profile, std::strlen(profile));
    uint64_t entry_seed = Hash(entry, std::strlen(entry), profile_seed);
    uint64_t hash = Hash(src.data(), src.size(), entry_seed);
    ModuleBuild& m = modules_[hash];
    if (!m) {
        m = std::make_shared<Build<VkShaderModule>>([this, src = std::move(src), entry, profile, hash] {
            return CreateModule(src, entry, profile, hash);
        });
    }
    return hash;
}

VkShaderModule VulkanBackend::CreateModule(const std::string& src, const char* entry, const char* profile,
                                           uint64_t hash) {
    auto t = PerfClock::now();
    fs::path file;
    uint64_t key = Hash(&hash, sizeof(hash), spirv_seed_);
    ComPtr<ID3DBlob> code;
    if (!cache_dir_.empty()) {
        file = SpirvFile(cache_dir_, key);
        code = ReadSpirvFile(file, key);
    }
    if (code) {
        spirv_read_++;
    } else {
        spirv_compiled_++;
        std::string errors;
        code = CompileSpirv(src, entry, profile, errors);
        if (!code) {
            LOGE("vulkan: %s compile failed: %s", profile, errors.c_str());
            LOGE("%s", src.c_str());
        } else if (!file.empty()) {
            WriteSpirvFile(file, key, code.Get());
        }
    }
    spirv_us_ += uint64_t(PerfMs(t) * 1000);
    if (!code) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code->GetBufferSize();
    ci.pCode = static_cast<const uint32_t*>(code->GetBufferPointer());
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(device_, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

PipelineBuild VulkanBackend::PipelineOf(uint64_t vs, uint64_t gs, uint64_t ps,
                                        std::function<VkPipeline(const StageModules&)> create) {
    ModuleBuild vb = modules_[vs], gb = gs ? modules_[gs] : nullptr, pb = modules_[ps];
    return std::make_shared<Build<VkPipeline>>([vb, gb, pb, create = std::move(create)] {
        StageModules m{vb->Get(), gb ? gb->Get() : VK_NULL_HANDLE, pb->Get()};
        bool made = m.vs && m.ps && (m.gs || !gb);
        return made ? create(m) : VkPipeline(VK_NULL_HANDLE);
    });
}

VkPipeline VulkanBackend::Finish(Build<VkPipeline>& b) {
    if (b.Ready()) return b.Get();
    PerfScope perf_wait{g_perf.compile};
    g_perf.waits++;
    return b.Get();
}

// null when the driver refuses it
VkPipeline VulkanBackend::CreateGraphicsPipeline(const PipelineParts& p) {
    VkPipelineShaderStageCreateInfo stages[3] = {};
    uint32_t n = 0;
    auto stage = [&](VkShaderStageFlagBits bit, VkShaderModule m) {
        stages[n++] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, bit, m, "main"};
    };
    stage(VK_SHADER_STAGE_VERTEX_BIT, p.modules.vs);
    if (p.modules.gs) stage(VK_SHADER_STAGE_GEOMETRY_BIT, p.modules.gs);
    stage(VK_SHADER_STAGE_FRAGMENT_BIT, p.modules.ps);
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = p.topology;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    uint32_t colors = p.blend ? 1 : 0;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = colors;
    cb.pAttachments = p.blend;
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = uint32_t(p.dynamic.size());
    dy.pDynamicStates = p.dynamic.data();
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = colors;
    ri.pColorAttachmentFormats = &p.color;
    ri.depthAttachmentFormat = ri.stencilAttachmentFormat = p.depth_format;
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    gi.stageCount = n;
    gi.pStages = stages;
    gi.pVertexInputState = p.input;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = p.raster;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = p.depth;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = layout_;
    VkPipeline out = VK_NULL_HANDLE;
    auto t = PerfClock::now();
    if (vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &gi, nullptr, &out) != VK_SUCCESS) out = VK_NULL_HANDLE;
    pipeline_us_ += uint64_t(PerfMs(t) * 1000);
    pipelines_made_++;
    new_pipelines_++;
    pipeline_write_failed_ = false;
    last_pipeline_ = std::chrono::steady_clock::now();
    return out;
}

// Reads pipeline.bin into a new pipeline cache. With XBE_NO_SHADER_CACHE the renderer keeps nothing on disk and makes
// its pipelines without a cache.
void VulkanBackend::OpenShaderCache() {
    if (diag::NoShaderCache()) {
        LOGR("vulkan: shader cache off (XBE_NO_SHADER_CACHE)");
        return;
    }
    cache_dir_ = app::ExeDir() / "shadercache";
    RemoveStaleTempFiles(cache_dir_);
    RemoveStaleTempFiles(cache_dir_ / "spirv");
    std::string id = SpirvCompilerId();
    spirv_seed_ = Hash(id.data(), id.size());
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(physical_, &p);
    const char* why = nullptr;
    std::vector<uint8_t> data = ReadPipelineFile(cache_dir_ / "pipeline.bin", p, why);
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = data.size();
    ci.pInitialData = data.data();
    VkResult made = vkCreatePipelineCache(device_, &ci, nullptr, &pipeline_cache_);
    if (made != VK_SUCCESS && !data.empty()) {
        why = "refused by the driver";
        data.clear();
        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        made = vkCreatePipelineCache(device_, &ci, nullptr, &pipeline_cache_);
    }
    if (made != VK_SUCCESS) pipeline_cache_ = VK_NULL_HANDLE;
    pipeline_bytes_ = data.size();
    if (why)
        LOGR("vulkan: shader cache in shadercache/ for %s, pipeline.bin not read: %s", id.c_str(), why);
    else
        LOGR("vulkan: shader cache in shadercache/ for %s, pipeline.bin of %zu bytes read", id.c_str(), data.size());
}

// Writes pipeline.bin when the size of the driver's cache data differs from the file's. A cache grows with each new
// pipeline. MoltenVK gives the same pipelines back in another order, so a start that made only the pipelines it read
// from the file has data of the same size and writes nothing.
void VulkanBackend::SavePipelineCache() {
    uint64_t unsaved = new_pipelines_.exchange(0);
    if (!pipeline_cache_) return;
    size_t bytes = 0;
    std::vector<uint8_t> data;
    VkResult got = VK_INCOMPLETE;
    while (got == VK_INCOMPLETE) {
        if (vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, nullptr) != VK_SUCCESS || !bytes) return;
        data.resize(bytes);
        got = vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, data.data());
    }
    if (got != VK_SUCCESS) return;
    data.resize(bytes);
    const char* what = "unchanged";
    if (bytes != pipeline_bytes_) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(physical_, &p);
        PipelineFileHead head = PipelineHead(p);
        head.bytes = bytes;
        head.hash = Hash(data.data(), bytes);
        what = "not written";
        if (WriteWholeFile(cache_dir_ / "pipeline.bin", &head, sizeof(head), data.data(), bytes)) {
            pipeline_bytes_ = bytes;
            what = "written";
        } else {
            new_pipelines_ += unsaved;
            pipeline_write_failed_ = true;
        }
    }
    LOGR("vulkan: pipeline.bin of %zu bytes %s | since the start: %llu shaders compiled and %llu read from "
         "shadercache/ in %.0f ms, %llu pipelines made in %.0f ms",
         bytes, what, (unsigned long long)spirv_compiled_, (unsigned long long)spirv_read_, spirv_us_ / 1000.0,
         (unsigned long long)pipelines_made_, pipeline_us_ / 1000.0);
}

uint64_t PassHash(const PassKey& k) {
    uint64_t h = Hash(&k.hlsl, sizeof(k.hlsl));
    h = Hash(k.vs, std::strlen(k.vs), h);
    h = Hash(k.ps, std::strlen(k.ps), h);
    const uint32_t tail[3] = {uint32_t(k.format), uint32_t(k.over), uint32_t(k.mask)};
    return Hash(tail, sizeof(tail), h);
}

PipelineBuild VulkanBackend::EnsurePass(const PassKey& k) {
    PipelineBuild& p = pass_pipelines_[PassHash(k)];
    if (!p) {
        p = PipelineOf(EnsureModule(k.hlsl, k.vs, "vs_6_0"), 0, EnsureModule(k.hlsl, k.ps, "ps_6_0"),
                       [this, k](const StageModules& m) { return CreatePass(k, m); });
    }
    return p;
}

VkPipeline VulkanBackend::CreatePass(const PassKey& k, const StageModules& m) {
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = k.mask;
    if (k.over) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    }
    bool depth_only = k.format == VK_FORMAT_UNDEFINED;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = ds.depthWriteEnable = depth_only;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    PipelineParts parts{.modules = m, .input = &input,
                        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .raster = &rs, .depth = &ds,
                        .blend = depth_only ? nullptr : &blend, .color = k.format,
                        .depth_format = depth_only ? kDepthVk : VK_FORMAT_UNDEFINED, .dynamic = kPassDynamic};
    VkPipeline p = CreateGraphicsPipeline(parts);
    if (!p) LOGE("vulkan: the %s pass's pipeline failed", k.ps);
    return p;
}

// the full screen triangle into the open target: constants at b0 and b1, views at t0 to t3, the clamp samplers
void VulkanBackend::DrawFullScreen(VkPipeline p, const void* constants, size_t bytes,
                                   const VkImageView views[kStages]) {
    Alloc cb = Upload(kPassConstantBytes, ubo_align_);
    if (!cb.cpu) return;
    std::memcpy(cb.cpu, constants, bytes);
    binds_ = {};  // a pass pipeline keeps none of a draw's state
    vkCmdBindPipeline(Cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    Bindings b{};
    b.cb[0] = b.cb[1] = {cb.buffer, cb.offset, kPassConstantBytes};
    for (uint32_t i = 0; i < kStages; i++) b.views[i] = views[i];
    b.samplers[0] = linear_;
    PushBindings(b);
    vkCmdDraw(Cmd(), 3, 1, 0, 0);
}

// into the open target, which SetBlitTarget or the caller set with its viewport; src readable
void VulkanBackend::Blit(VkImageView src, const float uvrect[4], const BlitOptions& o) {
    VkPipeline p = Finish(*EnsurePass({kBlitHlsl, "vs", "psmain", Vk(o.rtv), o.over}));
    if (!p) return;
    float c[8] = {uvrect[0], uvrect[1], uvrect[2], uvrect[3],
                  o.gamma ? 1.0f : 0.0f, o.alpha ? 1.0f : 0.0f, float(o.taps), o.mul};
    const VkImageView views[kStages] = {src, lut_.view};
    DrawFullScreen(p, c, sizeof(c), views);
}

void VulkanBackend::ClearImage(Image& img) {
    Transition(img, kCopyDest);
    EndRendering();
    VkClearColorValue zero{};
    VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(Cmd(), img.image, kCopyDest, &zero, 1, &all);
}

// a smaller depth surface laid on the depth buffer's memory is a target of its own
uint64_t VulkanBackend::SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const {
    uint64_t key = TargetMapKey(data, depth);
    bool small_depth = depth && (gw != guest_w_ || gh != guest_h_);
    if (!small_depth) return key;
    return key | uint64_t(gw) << kKeyWidthShift | uint64_t(gh) << kKeyHeightShift;
}

// the surface's target at its size, null when there is none
Target* VulkanBackend::FindTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint32_t data = mem::VirtualFromPhysical(s.data);
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s, gw, gh);
    auto it = targets_.find(SizedTargetKey(data, depth, gw, gh));
    if (it == targets_.end() || it->second.gw != gw || it->second.gh != gh) return nullptr;
    UpdateTargetUsed(data);
    return &it->second;
}

// the surface's target, made again at its size when that changed
Target* VulkanBackend::EnsureTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint32_t data = mem::VirtualFromPhysical(s.data);
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s, gw, gh);
    uint64_t key = SizedTargetKey(data, depth, gw, gh);
    UpdateTargetUsed(data);
    auto it = targets_.find(key);
    if (it != targets_.end() && it->second.gw == gw && it->second.gh == gh) return &it->second;
    if (it != targets_.end()) ReleaseTarget(it);
    Target t;
    t.depth = depth;
    t.gw = gw;
    t.gh = gh;
    if (!CreateTargetResource(t)) return nullptr;
    g_perf.targets++;
    t.data = data;
    t.bytes = depth ? gw * gh * 4 : GuestPitch(gw) * gh;
    t.epoch = DirtyEpoch(data);
    t.sig = MemSig(data, t.bytes);
    auto& ref = targets_[key] = std::move(t);
    return &ref;
}

// a resized target goes, after the instance drawing to it
void VulkanBackend::ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it) {
    Target& t = it->second;
    if (bound_rt_ == &t || bound_ds_ == &t) bound_rt_ = bound_ds_ = nullptr;
    Retire(t.img);
    Retire(t.fb);
    targets_.erase(it);
}

// the host image of a new target at render scale, cleared as a new Direct3D target starts
bool VulkanBackend::CreateTargetResource(Target& t) {
    t.pad = FramePad(t.gw, t.gh, guest_w_, guest_h_, widen_);
    t.w = std::max(1u, uint32_t(std::lround((t.gw + 2 * t.pad) * scale_)));
    t.h = std::max(1u, uint32_t(std::lround(t.gh * scale_)));
    ImageDesc d{t.depth ? kDepthVk : Vk(t.fmt), t.w, t.h, t.depth ? kDepthUsage : kColorUsage};
    if (!CreateImage(d, t.img)) return false;
    ClearWhole(t.img, t.depth);
    return true;
}

// depth to the far plane, colour to transparent black
void VulkanBackend::ClearWhole(Image& img, bool depth) {
    EndRendering();
    Transition(img, kCopyDest);
    VkImageSubresourceRange all{img.aspect, 0, 1, 0, 1};
    if (depth) {
        VkClearDepthStencilValue cleared{kDepthFar, 0};
        vkCmdClearDepthStencilImage(Cmd(), img.image, kCopyDest, &cleared, 1, &all);
        return;
    }
    VkClearColorValue black{};
    vkCmdClearColorImage(Cmd(), img.image, kCopyDest, &black, 1, &all);
}

void VulkanBackend::ReleaseTargets() {
    EndRendering();
    for (auto& [key, t] : targets_) {
        Retire(t.img);
        Retire(t.fb);
    }
    targets_.clear();
    bound_rt_ = bound_ds_ = nullptr;
}

void VulkanBackend::UpdateTargetUsed(uint32_t data) {
    for (const UsedTarget& u : recent_used_) {
        if (u.data == data && u.frame == presents_) return;
    }
    target_used_[data] = presents_;
    recent_used_[recent_used_next_++ % recent_used_.size()] = {data, presents_};
}

// long unused: the title freed it and other data is at this address now
bool VulkanBackend::TargetStale(uint32_t data) const {
    auto it = target_used_.find(data);
    uint64_t used = it == target_used_.end() ? 0 : it->second;
    return presents_ - used > kStaleFrames;
}

// BGRA pixels into a new w x h image, readable once the uploads have run
bool VulkanBackend::CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w, uint32_t h,
                                       Image& out) {
    if (!CreateImage({VK_FORMAT_B8G8R8A8_UNORM, w, h, kTextureUsage}, out)) return false;
    Alloc a = Upload(uint64_t(w) * h * 4, 16);
    if (!a.cpu) {
        Retire(out);
        return false;
    }
    for (uint32_t y = 0; y < h; y++) std::memcpy(a.cpu + size_t(y) * w * 4, &px[size_t(y) * pitch], w * 4);
    UploadTransition(out, kCopyDest);
    VkBufferImageCopy c{a.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyBufferToImage(CurrentFrame().upload, a.buffer, out.image, kCopyDest, 1, &c);
    UploadTransition(out, kReadOnly);
    return true;
}

// CPU pixels of a color surface into its host target, scaled
void VulkanBackend::UploadTarget(Target& t, const Surface& s) {
    g_perf.rtups++;
    TextureDesc d;
    if (!Describe(s.header, d) || Format(d.format).depth) return;
    std::vector<uint8_t> px;
    uint32_t pitch;
    // after a Sync only the pixels the CPU changed go over the picture, which stays at render scale
    bool over = !t.drawn && d.width == t.gw && d.height == t.gh && t.read.size() == size_t(t.gw) * t.gh * 4;
    if (over) {
        pitch = t.gw * 4;
        px = LatchCpuChanges(t);
    } else {
        DecodeLevel(d, 0, 0, static_cast<const uint8_t*>(kernel::HostPtr(d.data)), nullptr, px, pitch);
    }
    Image tex;
    if (!CreatePixelTexture(px, pitch, d.width, d.height, tex)) return;
    SetBlitTarget(t.img);
    // console pixels land between the side columns of a widened frame target
    if (t.pad) SetViewport(t.pad * HostScale(t), 0, t.gw * HostScale(t), float(t.h));
    float uv[4] = {0, 0, 1, 1};
    Blit(tex.view, uv, {.alpha = true, .mul = 1 / t.range, .rtv = t.fmt, .over = over});
    Retire(tex);
    t.epoch = DirtyEpoch(t.data);
    t.sig = MemSig(t.data, t.bytes);
}

// a copy of the target to read while drawing to it
VkImageView VulkanBackend::Feedback(Target& t) {
    if (!t.fb.image && !CreateImage({Vk(t.fmt), t.w, t.h, kTextureUsage}, t.fb)) return VK_NULL_HANDLE;
    Transition(t.img, kCopySource);
    Transition(t.fb, kCopyDest);
    EndRendering();
    VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy c{layer, {0, 0, 0}, layer, {0, 0, 0}, {t.w, t.h, 1}};
    vkCmdCopyImage(Cmd(), t.img.image, kCopySource, t.fb.image, kCopyDest, 1, &c);
    Transition(t.fb, kReadOnly);
    return t.fb.view;
}

float VulkanBackend::TargetScale() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw) return 1;
    return HostScale(*t);
}

// a depth buffer drawn as colour into another depth buffer's memory: copied as depth
bool VulkanBackend::DepthCopy(const State& s) {
    TextureDesc d;
    if (!s.rt.header || !s.textures[0] || !Describe(s.textures[0], d) || Format(d.format).depth || d.cube ||
        d.depth != 1) {
        return false;
    }
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s.rt, gw, gh);
    auto di = targets_.find(SizedTargetKey(mem::VirtualFromPhysical(s.rt.data), true, gw, gh));
    auto si = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
    if (di == targets_.end() || si == targets_.end() || di == si) return false;
    VkPipeline p = Finish(*EnsurePass({kDepthHlsl, "vs", "psmain", VK_FORMAT_UNDEFINED}));
    if (!p) return false;
    Target& dst = di->second;
    Target& src = si->second;
    if (cap_.file) fprintf(cap_.file, "%04u depth copy %08X to %08X\n", cap_.i++, src.data, dst.data);
    Transition(src.img, kReadOnly);
    BeginRendering(nullptr, &dst.img);
    SetFullViewport(dst.w, dst.h);
    const VkImageView views[kStages] = {src.img.view};
    float none[4] = {};
    DrawFullScreen(p, none, sizeof(none), views);
    dst.drawn = true;
    return true;
}

bool VulkanBackend::BindTargets(const State& s) {
    Target* rt = EnsureTarget(s.rt, false);
    Target* ds = s.rs[kRsZEnable] || s.rs[kRsStencilEnable] ? EnsureTarget(s.zs, true) : nullptr;
    if (rt && ds && (rt->w != ds->w || rt->h != ds->h)) ds = nullptr;
    if (!rt && !ds) return false;
    if (rt) {
        if (LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
        rt->drawn = true;
    }
    if (ds) ds->drawn = true;
    bound_rt_ = rt;
    bound_ds_ = ds;
    return true;
}

void VulkanBackend::EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh) {
    auto [it, fresh] = shader_src_.try_emplace(sh.vkey);
    if (fresh) {
        std::string src = ReversedDepthHlsl(VertexHlsl(s, a, sh));
        if (sh.quad) src = QuadHlsl(std::move(src));
        it->second = EnsureModule(std::move(src), "main", "vs_6_0");
    }
    sh.vh = it->second;
}

bool VulkanBackend::BindStageTexturesAndTargets(const State& s, DrawTextures& stages) {
    draw_rt_ = bound_rt_;
    draw_ds_ = bound_ds_;
    {
        PerfScope perf_bind{g_perf.bind};
        for (int i = 0; i < int(kStages); i++) stages.view[i] = BindTexture(s, i, stages);
    }
    // a texture's target may have been made again under the bound ones
    if (bound_rt_ != draw_rt_ || bound_ds_ != draw_ds_) return BindTargets(s);
    return true;
}

VkImageView VulkanBackend::BindTexture(const State& s, int stage, DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    info = {};
    stages.rt[stage] = false;
    stages.k[stage] = 1;
    stages.wide[stage] = 0;
    stages.levels[stage] = 1;
    TextureDesc d;
    if (!s.textures[size_t(stage)] || !Describe(s.textures[size_t(stage)], d)) return VK_NULL_HANDLE;
    const FormatInfo& fi = Format(d.format);
    info.kind = TextureKind(d);
    info.rect = d.linear;
    // rendered by the GPU: sample the target itself; DXT data loaded over a target's memory is not it
    auto tit = targets_.find(SizedTargetKey(d.data, fi.depth, d.width, d.height));
    if (tit != targets_.end() && !d.cube && d.depth == 1 && !fi.compressed) {
        return BindTargetTexture(s, stage, d, tit->second, stages);
    }
    return BindGuestTexture(s, stage, d, fi, stages);
}

VkImageView VulkanBackend::BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t,
                                             DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    if (&t == draw_ds_) return VK_NULL_HANDLE;
    bool feedback = &t == draw_rt_;
    stages.rt[stage] = true;
    info.flags |= kTexTarget;
    if (!t.depth && LatchCpuWrite(t)) {
        Surface su;
        su.header = s.textures[size_t(stage)];
        UploadTarget(t, su);
    }
    info.kind = kTex2D;
    // a pass shrinking it averages each tap over a console texel, else upscaled taps skip texels and ghost
    Target* rt = FindTarget(s.rt, false);
    float k = HostScale(t) / stages.k[stage];
    stages.sides[stage] = SidesShare(t.gw, t.pad);
    if (!t.depth && k > kUpscaledMin && rt && rt != &t && (t.gw > rt->gw || t.gh > rt->gh)) {
        stages.wide[stage] = k;
        info.flags |= kTexWide;
    }
    // the console reads the pixels it is about to overwrite: give the draw a copy
    if (feedback) return Feedback(t);
    if (t.depth) info.shadow = ShadowDepthKind(d.format);
    Transition(t.img, kReadOnly);
    return t.img.view;
}

bool SameTexture(const Tex& tx, const TextureDesc& d) {
    return tx.img.image && tx.d.format == d.format && tx.d.width == d.width && tx.d.height == d.height &&
           tx.d.depth == d.depth && tx.d.levels == d.levels && tx.d.cube == d.cube && tx.d.pitch == d.pitch;
}

// a texture in guest memory: made again when its layout changed, uploaded again when its bytes did
VkImageView VulkanBackend::BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                            DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    StagePalette palette;
    ReadStagePalette(s, stage, d, palette);
    const uint64_t key = uint64_t(palette.va) << 32 | d.data;
    const uint32_t* colours = palette.va ? palette.colours : nullptr;
    Tex& tx = textures_[key];
    uint32_t total = TotalSize(d);
    bool same = SameTexture(tx, d);
    if (!same && !CreateTexture(tx, d, fi, key)) return VK_NULL_HANDLE;
    // cheap change check once per frame: lock epochs plus a sample of the bytes
    if (tx.frame != presents_ + 1 || !same || tx.palette != palette.hash) {
        tx.frame = presents_ + 1;
        tx.palette = palette.hash;
        const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
        auto perf_t = PerfClock::now();
        uint64_t sig = MemSig(d.data, total) ^ DirtyEpoch(d.data) ^ palette.hash;
        g_perf.sig += PerfMs(perf_t);
        if (sig != tx.sig || !same) {
            PerfScope perf_up{g_perf.texup};
            g_perf.texups++;
            g_perf.texup_bytes += total;
            tx.sig = sig;
            UploadTexture(tx, d, p, colours);
            tx.pack_gen = 0;
        }
    }
    if (tx.pack_gen != texturedumper::Generation()) LatchPackKey(tx, d, fi, colours);
    if (tx.pack_key) LatchPackImage(tx);
    const Tex& drawn = tx.swap ? *tx.swap : tx;
    stages.levels[stage] = drawn.levels;
    if (fi.depth) info.shadow = ShadowDepthKind(d.format);
    return drawn.img.view;
}

// false when the texture could not be made, its entry dropped
bool VulkanBackend::CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key) {
    g_perf.newtex++;
    Retire(tx.img);
    tx = Tex{};
    tx.d = d;
    tx.fmt = HostFormat(fi.host);
    tx.w = d.width;
    tx.h = d.height;
    tx.levels = d.levels;
    if (fi.compressed && ((tx.w & 3) || (tx.h & 3))) {
        tx.w = (tx.w + 3) & ~3u;
        tx.h = (tx.h + 3) & ~3u;
        tx.levels = 1;
    }
    ImageDesc id{Vk(tx.fmt), tx.w, tx.h, kTextureUsage};
    id.depth = d.depth;
    id.levels = tx.levels;
    id.cube = d.cube;
    if (!CreateImage(id, tx.img)) {
        textures_.erase(key);
        return false;
    }
    return true;
}

// rows of row_size bytes into out, rows apart by row_size, slices of rows each; rows px lacks are zero
void FillLevelRows(uint8_t* out, uint32_t row_size, uint32_t rows, uint32_t slices, const std::vector<uint8_t>& px,
                   uint32_t pitch) {
    size_t src_rows = pitch ? px.size() / pitch / std::max(slices, 1u) : 0;
    for (uint32_t z = 0; z < slices; z++) {
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t* dst = out + (size_t(z) * rows + y) * row_size;
            if (y < src_rows) {
                std::memcpy(dst, &px[(size_t(z) * src_rows + y) * pitch], std::min<size_t>(pitch, row_size));
            } else {
                std::memset(dst, 0, row_size);
            }
        }
    }
}

// on the upload commands, the image already a copy destination
void VulkanBackend::UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px,
                                       uint32_t pitch) {
    uint32_t w = std::max(1u, tx.w >> l);
    uint32_t h = std::max(1u, tx.h >> l);
    uint32_t slices = std::max(1u, tx.d.depth >> l);
    bool bc = Compressed(tx.fmt);
    uint32_t blocks_w = bc ? (w + 3) / 4 : w;
    uint32_t rows = bc ? (h + 3) / 4 : h;
    uint32_t row_size = blocks_w * FormatBytes(tx.fmt);
    Alloc a = Upload(uint64_t(row_size) * rows * slices, 16);
    if (!a.cpu) return;
    FillLevelRows(a.cpu, row_size, rows, slices, px, pitch);
    // the buffer's rows in texels: whole blocks for BC
    VkBufferImageCopy c{a.offset, bc ? blocks_w * 4 : w, bc ? rows * 4 : h, {VK_IMAGE_ASPECT_COLOR_BIT, l, f, 1},
                        {0, 0, 0}, {w, h, slices}};
    vkCmdCopyBufferToImage(CurrentFrame().upload, a.buffer, tx.img.image, kCopyDest, 1, &c);
}

void VulkanBackend::UploadTexture(Tex& tx, const TextureDesc& d, const uint8_t* p, const uint32_t* colours) {
    UploadTransition(tx.img, kCopyDest);
    uint32_t faces = d.cube ? 6 : 1;
    std::vector<uint8_t> px;
    for (uint32_t f = 0; f < faces; f++) {
        for (uint32_t l = 0; l < tx.levels; l++) {
            uint32_t pitch;
            DecodeLevel(d, l, f, p, colours, px, pitch);
            UploadTextureLevel(tx, f, l, px, pitch);
        }
    }
    UploadTransition(tx.img, kReadOnly);
}

// after new bytes or a texture setting change: the name the pack and the dumps know the bytes by
void VulkanBackend::LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
    tx.pack_gen = texturedumper::Generation();
    tx.swap = nullptr;
    uint64_t key = texturedumper::Key(d, fi, p, colours);
    texturedumper::Dump(key, d, p, colours);
    // dumping alone keys the bytes too: the pack image is not drawn then
    tx.pack_key = texturedumper::Replacing() ? key : 0;
}

// the pack image for tx's bytes once it has loaded; textures with the same bytes share its GPU copy
void VulkanBackend::LatchPackImage(Tex& tx) {
    auto it = pack_textures_.find(tx.pack_key);
    if (it == pack_textures_.end()) {
        texturedumper::Image img;
        texturedumper::Lookup got = texturedumper::Take(tx.pack_key, img);
        if (got == texturedumper::Lookup::Loading) return;
        if (got == texturedumper::Lookup::None) {
            tx.pack_key = 0;
            return;
        }
        it = pack_textures_.emplace(tx.pack_key, Tex{}).first;
        CreatePackTexture(it->second, img);
    }
    if (it->second.img.view) tx.swap = &it->second;
    tx.pack_key = 0;
}

void VulkanBackend::CreatePackTexture(Tex& r, const texturedumper::Image& img) {
    r.fmt = img.format;
    r.levels = uint32_t(img.levels.size());
    r.w = img.width;
    r.h = img.height;
    ImageDesc d{Vk(r.fmt), r.w, r.h, kTextureUsage};
    d.levels = r.levels;
    if (!CreateImage(d, r.img)) {
        LOGE("texture pack: a %ux%u image could not be made", img.width, img.height);
        return;
    }
    UploadTransition(r.img, kCopyDest);
    for (uint32_t l = 0; l < r.levels; l++) UploadTextureLevel(r, 0, l, img.levels[l].px, img.levels[l].pitch);
    UploadTransition(r.img, kReadOnly);
}

// the pack's files changed: each image is made again when next drawn; Generation moved on, so every texture lets
// go of its old copy before it draws
void VulkanBackend::ReleasePackTextures() {
    for (auto& [key, tx] : pack_textures_) Retire(tx.img);
    pack_textures_.clear();
}

void VulkanBackend::EnsurePixelShader(const PixelKey& pk, DrawShaders& sh) {
    // pixel shaders share the map with vertex shaders, the salt keeps their keys apart
    auto [it, fresh] = shader_src_.try_emplace(sh.pkey ^ kPixelKeySalt);
    if (fresh) it->second = EnsureModule(PixelHlsl(pk), "main", "ps_6_0");
    sh.ph = it->second;
}

void VulkanBackend::BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k) {
    std::memset(&k, 0, sizeof(k));
    k.vs = vh;
    k.ps = ph;
    k.regs = a.regs;
    for (int r = 0; r < 16; r++) {
        if ((a.regs >> r) & 1) {
            const VertexElement& e = a.elements[size_t(r)];
            k.elements[r] = e.format | uint32_t(e.buffer) << 8 | uint32_t(e.offset) << 16;
        }
    }
    k.topo = uint32_t(a.topology);
    k.has_rt = bound_rt_ != nullptr;
    k.has_ds = bound_ds_ != nullptr;
    k.rtfmt = bound_rt_ ? bound_rt_->fmt : 0;
    KeyBlend(s, k);
    if (k.has_ds) KeyDepthStencil(s, a, bound_ds_, k);
    KeyRasterizer(s, a, k);
}

VkPipeline VulkanBackend::EnsurePipeline(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                                         const PsoKey& k, StandInDraw& stand_in) {
    PipelineBuild& own = pipelines_[Hash(&k, sizeof(k))];
    bool fresh = !own;
    if (fresh) {
        g_perf.psos++;
        // a point is drawn as its whole console pixel, or a sprite as its square, by a geometry shader
        bool points = k.topo == uint32_t(Topology::Points);
        uint64_t gh = points ? EnsureModule(k.sprite ? SpriteHlsl() : PointHlsl(), "main", "gs_6_0") : 0;
        own = PipelineOf(k.vs, gh, k.ps, [this, k](const StageModules& m) { return CreatePipeline(k, m); });
    }
    if (own->Ready()) return own->Get();
    if (VkPipeline p = FindStandIn(s, a, sh, pk, k, stand_in)) {
        if (fresh) builds_->Add(own);
        g_perf.stood_in++;
        return p;
    }
    return Finish(*own);
}

VkPipeline VulkanBackend::CreatePipeline(const PsoKey& k, const StageModules& m) {
    bool points = k.topo == uint32_t(Topology::Points);
    // ATTR0 to ATTR15 in register order, as the vertex shaders declare their inputs
    VkVertexInputAttributeDescription attrs[16];
    VkVertexInputBindingDescription binds[16];
    uint32_t na = 0;
    uint32_t nb = 0;
    for (uint32_t r = 0; r < 16; r++) {
        if (!((k.regs >> r) & 1)) continue;
        uint32_t e = k.elements[r];
        uint32_t buffer = (e >> 8) & 0xFF;
        attrs[na] = {na, buffer, Vk(DXGI_FORMAT(e & 0xFF)), e >> 16};
        na++;
        nb = std::max(nb, buffer + 1);
    }
    for (uint32_t b = 0; b < nb; b++) binds[b] = {b, 0, VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = nb;
    input.pVertexBindingDescriptions = binds;
    input.vertexAttributeDescriptionCount = na;
    input.pVertexAttributeDescriptions = attrs;

    // points are drawn by the geometry shader solid, front facing and never culled
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    bool wire = k.fill == kFillWireframe && wireframe_ && !points;
    rs.polygonMode = wire ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.cullMode = k.cull && !points ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = k.ccw && !points ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = k.zbias || k.zslope;
    rs.depthBiasConstantFactor = float(k.zbias);
    rs.depthBiasSlopeFactor = k.zslope;
    rs.lineWidth = 1;

    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = k.zen;
    ds.depthWriteEnable = k.zwrite;
    ds.depthCompareOp = ReversedCmp(k.zfunc);
    ds.stencilTestEnable = k.sten;
    ds.front = {StencilOp(k.sfail), StencilOp(k.spass), StencilOp(k.szfail), Cmp(k.sfunc), k.smask, k.swmask, 0};
    ds.back = ds.front;

    VkPipelineColorBlendAttachmentState blend = BlendState(k.blend, k.src, k.dst, k.op, k.wmask);
    uint32_t dynamic = nb ? uint32_t(std::size(kDrawDynamic)) : kDrawDynamicNoVertices;
    PipelineParts parts{.modules = m, .input = &input, .topology = TopologyClass(k.topo),
                        .raster = &rs, .depth = &ds, .blend = k.has_rt ? &blend : nullptr,
                        .color = k.has_rt ? Vk(DXGI_FORMAT(k.rtfmt)) : VK_FORMAT_UNDEFINED,
                        .depth_format = k.has_ds ? kDepthVk : VK_FORMAT_UNDEFINED,
                        .dynamic = std::span(kDrawDynamic, dynamic)};
    VkPipeline p = CreateGraphicsPipeline(parts);
    if (!p) LOGE("vulkan: pipeline creation failed");
    return p;
}

VkPipeline VulkanBackend::FindStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                                      const PsoKey& k, StandInDraw& out) {
    bool wire = k.fill == kFillWireframe && wireframe_;
    if (wire || k.topo == uint32_t(Topology::Points)) return VK_NULL_HANDLE;
    PipelineBuild b = EnsureStandIn(MakeStandInKey(k, MakeStandInPixelKey(pk)));
    if (!b->Ready()) {
        builds_->AddFirst(b);
        return VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        out.streams.offset[i] = out.vertex_bytes;
        out.streams.stride[i] = a.buffers[i].stride;
        out.vertex_bytes += (a.buffers[i].bytes + 15) & ~15u;
    }
    out.used = b->Get() && FillStandIn(s, a, sh, pk, out.streams, out.constants);
    return out.used ? b->Get() : VK_NULL_HANDLE;
}

PipelineBuild VulkanBackend::EnsureStandIn(const StandInKey& k) {
    PipelineBuild& p = stand_ins_[k];
    if (!p) {
        if (!stand_in_vs_hash_) stand_in_vs_hash_ = EnsureModule(StandInVertexHlsl(), "main", "vs_6_0");
        auto [ps, fresh] = stand_in_ps_hashes_.try_emplace(k.pixel);
        if (fresh) ps->second = EnsureModule(StandInPixelHlsl(k.pixel), "main", "ps_6_0");
        p = PipelineOf(stand_in_vs_hash_, 0, ps->second,
                       [this, k](const StageModules& m) { return CreateStandIn(k, m); });
    }
    return p;
}

VkPipeline VulkanBackend::CreateStandIn(const StandInKey& k, const StageModules& m) {
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend = BlendState(k.blend, k.src, k.dst, k.op, k.write_mask);
    PipelineParts parts{.modules = m, .input = &input, .topology = TopologyClass(k.topology),
                        .raster = &rs, .depth = &ds, .blend = k.color_format ? &blend : nullptr,
                        .color = Vk(DXGI_FORMAT(k.color_format)),
                        .depth_format = k.depth ? kDepthVk : VK_FORMAT_UNDEFINED, .dynamic = kStandInDynamic};
    VkPipeline p = CreateGraphicsPipeline(parts);
    if (!p) LOGE("vulkan: a stand-in pipeline failed, its draws wait for their own pipelines");
    return p;
}

// false when the ring has no room left for them
bool VulkanBackend::UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k,
                                    const DrawTextures& stages, GuestExtent size, DrawConstants& c, Bindings& b) {
    FillSurfaceConstants(s, size, sh.prog, c);
    // points: host pixels per console pixel, also keeps them off the far edge pull out of screen passes
    if (k.topo == uint32_t(Topology::Points)) c.surf[3] = TargetScale();
    FillFogConstants(s, sh.prog, c);
    FillCombinerConstants(s, c);
    FillDepthConstants(s, sh, k, c);
    bool reads_target = stages.rt[0] || stages.rt[1] || stages.rt[2] || stages.rt[3];
    float rt_shift = reads_target ? RenderTargetShift(s, sh, TargetScale()) : 0.0f;
    FillTextureConstants(s, stages, rt_shift, c);
    if (sh.fixed_transform) {
        FillTransformConstants(s, size, c);
        FillLightConstants(s, sh.fk, c);
    }
    // With XBE_NO_DRAW_REUSE the constants of this draw are not kept for the next one. Every draw then uploads both
    // blocks and copies nothing more, as before the reuse.
    bool keep = !diag::NoDrawReuse();
    decltype(State::vsc) widened;
    const auto& vsc = DrawVertexConstants(s, size, widened);
    Alloc vc = last_vsc_at_, dc = last_dc_at_;
    if (!vc.cpu || std::memcmp(last_vsc_.data(), vsc.data(), sizeof(vsc))) {
        vc = Upload(sizeof(vsc), ubo_align_);
        if (!vc.cpu) return false;
        std::memcpy(vc.cpu, vsc.data(), sizeof(vsc));
        if (keep) {
            std::memcpy(last_vsc_.data(), vsc.data(), sizeof(vsc));
            last_vsc_at_ = vc;
        }
    }
    if (!dc.cpu || std::memcmp(&last_dc_, &c, sizeof(c))) {
        dc = Upload(sizeof(c), ubo_align_);
        if (!dc.cpu) return false;
        std::memcpy(dc.cpu, &c, sizeof(c));
        if (keep) {
            last_dc_ = c;
            last_dc_at_ = dc;
        }
    }
    b.cb[0] = {vc.buffer, vc.offset, sizeof(s.vsc)};
    b.cb[1] = {dc.buffer, dc.offset, sizeof(c)};
    return true;
}

// the console's built in border colours where one matches, else one of its own while the device has room
VkBorderColor BorderColor(const float c[4], bool custom) {
    bool black = c[0] == 0 && c[1] == 0 && c[2] == 0;
    bool white = c[0] == 1 && c[1] == 1 && c[2] == 1;
    if (black && c[3] == 0) return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (black && c[3] == 1) return VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    if (white && c[3] == 1) return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    if (custom) return VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    if (c[3] < 0.5f) return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    return c[0] + c[1] + c[2] < 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
}

VkSampler VulkanBackend::EnsureSampler(const SamplerDesc& d) {
    uint64_t key = Hash(&d, sizeof(d));
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    if (samplers_.size() >= kSamplersMax) {
        for (auto& [k, s] : samplers_) CurrentFrame().garbage.samplers.push_back(s);
        samplers_.clear();
        custom_borders_ = 0;
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VkFilter(d.mag);
    si.minFilter = VkFilter(d.min);
    si.mipmapMode = VkSamplerMipmapMode(d.mip);
    si.addressModeU = VkSamplerAddressMode(d.u);
    si.addressModeV = VkSamplerAddressMode(d.v);
    si.addressModeW = VkSamplerAddressMode(d.w);
    // the title can ask past the range the hardware takes
    si.mipLodBias = std::clamp(d.bias, -props_.limits.maxSamplerLodBias, props_.limits.maxSamplerLodBias);
#if !defined(_WIN32)
    if (!lod_bias_) si.mipLodBias = 0;
#endif
    si.anisotropyEnable = d.aniso > 1 && aniso_;
    si.maxAnisotropy = std::min(float(d.aniso), props_.limits.maxSamplerAnisotropy);
    si.compareEnable = d.compare != 0;
    si.compareOp = d.compare ? VkCompareOp(d.compare - 1) : VK_COMPARE_OP_NEVER;
    si.minLod = d.min_lod;
    si.maxLod = d.max_lod;
    VkSamplerCustomBorderColorCreateInfoEXT custom{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    si.borderColor = BorderColor(d.border, custom_border_ && custom_borders_ < custom_borders_max_);
    if (si.borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT) {
        std::memcpy(custom.customBorderColor.float32, d.border, sizeof(d.border));
        si.pNext = &custom;
        custom_borders_++;
    }
    VkSampler s = VK_NULL_HANDLE;
    vkCreateSampler(device_, &si, nullptr, &s);
    return samplers_[key] = s;
}

SamplerDesc StageSampler(const State& s, int i, const DrawTextures& stages, bool clamp, bool fixed, uint32_t aniso,
                         bool depth_linear) {
    SamplerDesc sd{};
    const auto& t = s.tss[size_t(i)];
    uint32_t mag = t[kTssMagFilter];
    uint32_t min = t[kTssMinFilter];
    uint32_t mip = t[kTssMipFilter];
    auto lin = [](uint32_t f) { return f >= kTexfLinear; };
    sd.min = lin(min) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sd.mag = lin(mag) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sd.mip = mip == kTexfLinear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    bool anisotropic = min == kTexfAnisotropic || mag == kTexfAnisotropic;
    uint32_t an = anisotropic ? std::max<uint32_t>(t[kTssMaxAnisotropy], 1) : 1;
    // forced only where the title filters across mip levels and the texture has them
    if (aniso && lin(min) && mip && stages.levels[i] > 1 && !stages.info[i].shadow) an = aniso;
    sd.aniso = std::min<uint32_t>(an, 16);
    // Direct3D's anisotropic filter is linear at every step
    if (sd.aniso > 1) {
        sd.min = sd.mag = VK_FILTER_LINEAR;
        sd.mip = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }
    // clamp: the draw's coordinates all lie in 0..1 (UnitTexcoords), so wrap is read as clamp, unless the fixed
    // function moves this stage's out of that range with a texture matrix or generates them
    if (fixed && ((t[kTssTexCoordIndex] >> 16 & 7) || (t[kTssTextureTransformFlags] & 7))) clamp = false;
    sd.u = Address(clamp && t[kTssAddressU] == kTaddressWrap ? kTaddressClamp : t[kTssAddressU]);
    sd.v = Address(clamp && t[kTssAddressV] == kTaddressWrap ? kTaddressClamp : t[kTssAddressV]);
    sd.w = Address(t[kTssAddressW]);
    sd.bias = Bits(t[kTssMipLodBias]);
    sd.min_lod = float(t[kTssMaxMipLevel]);
    sd.max_lod = mip ? VK_LOD_CLAMP_NONE : sd.min_lod;
    bool border = sd.u == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || sd.v == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                  sd.w == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    if (border) Color(t[kTssBorderColor], sd.border);
    if (stages.info[i].shadow) {
        // the console tests texel OP r, Vulkan tests r OP texel; both reversed (g_reversed_depth) keep the OP
        bool filtered = (lin(min) || lin(mag)) && depth_linear;
        sd.min = sd.mag = filtered ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sd.mip = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sd.compare = CmpFunc(s.rs[kRsShadowFunc]);
        sd.aniso = 1;
    }
    return sd;
}

// a stage without a texture reads zero from a stand in of its kind
void VulkanBackend::SetTextureViewsAndSamplers(const State& s, const Assembled& a, const DrawTextures& stages,
                                               Bindings& b) {
    bool fixed = !a.pretransformed && !((s.vs_handle & 1) && s.vs && !s.vs->program.empty());
    bool clamp = AnyStageWraps(s) && UnitTexcoords(a);
    uint32_t aniso = app::Get().aniso;
    for (int i = 0; i < int(kStages); i++) {
        b.views[i] = stages.view[i] ? stages.view[i] : dummy_[stages.info[i].kind].view;
        b.samplers[i] = EnsureSampler(StageSampler(s, i, stages, clamp, fixed, aniso, depth_linear_));
    }
}

// viewport covers the target, the guest viewport is in the shader; scissor clips to it
void VulkanBackend::SetViewportScissor(const State& s, uint32_t gw) {
    float W = float(bound_rt_ ? bound_rt_->w : bound_ds_->w);
    float H = float(bound_rt_ ? bound_rt_->h : bound_ds_->h);
    VkViewport vp{0, H, W, -H, 0, 1};  // y flipped, as SetViewport does
    VkRect2D rect = Rect(ViewportScissorRect(s, gw, (bound_rt_ ? bound_rt_ : bound_ds_)->pad, W, H));
    bool same = binds_.rasterizer && !std::memcmp(&vp, &binds_.viewport, sizeof(vp)) &&
                !std::memcmp(&rect, &binds_.scissor, sizeof(rect));
    if (same) return;
    vkCmdSetViewport(Cmd(), 0, 1, &vp);
    vkCmdSetScissor(Cmd(), 0, 1, &rect);
    binds_.rasterizer = true;
    binds_.viewport = vp;
    binds_.scissor = rect;
}

void VulkanBackend::SetBlendFactorStencilRef(const State& s) {
    float bf[4];
    Color(SimpleState(s, kMBlendColor), bf);
    uint32_t ref = SimpleState(s, kMStencilRef) & 0xFF;
    if (binds_.output && !std::memcmp(bf, binds_.blend, sizeof(bf)) && ref == binds_.stencil) return;
    vkCmdSetBlendConstants(Cmd(), bf);
    vkCmdSetStencilReference(Cmd(), VK_STENCIL_FACE_FRONT_AND_BACK, ref);
    binds_.output = true;
    std::memcpy(binds_.blend, bf, sizeof(bf));
    binds_.stencil = ref;
}

void VulkanBackend::CaptureTextures(const State& s, const DrawTextures& stages) {
    for (int i = 0; i < int(kStages); i++) {
        TextureDesc d;
        if (!s.textures[size_t(i)] || !Describe(s.textures[size_t(i)], d)) continue;
        bool tg = targets_.count(SizedTargetKey(d.data, Format(d.format).depth, d.width, d.height));
        VkImageView view = stages.view[i];
        fprintf(cap_.file, " | t%d %08X fmt %X %ux%u%s%s", i, d.data, d.format, d.width, d.height,
                tg ? " target" : "", view ? "" : " unbound");
        if (!view || tg || stages.info[i].kind != kTex2D || !cap_.seen.insert(d.data).second) continue;
        StagePalette palette;
        ReadStagePalette(s, i, d, palette);
        cap_tex_.push_back({uint64_t(palette.va) << 32 | d.data, d.data, d.width, d.height});
    }
}

bool VulkanBackend::SetStandIn(const StandInDraw& d, const Assembled& a, const PsoKey& k) {
    VkDeviceSize vertex_bytes = d.vertex_bytes + kStandInReadAhead;
    Alloc vertices = Upload(vertex_bytes, std::max<VkDeviceSize>(props_.limits.minStorageBufferOffsetAlignment, 16));
    Alloc constants = Upload(sizeof(d.constants), ubo_align_);
    if (!vertices.cpu || !constants.cpu) return false;
    for (uint32_t i = 0; i < a.buffer_count; i++)
        std::memcpy(vertices.cpu + d.streams.offset[i], a.buffers[i].src, a.buffers[i].bytes);
    std::memcpy(constants.cpu, &d.constants, sizeof(d.constants));
    VkDescriptorBufferInfo read[2] = {{constants.buffer, constants.offset, sizeof(d.constants)},
                                      {vertices.buffer, vertices.offset, vertex_bytes}};
    VkWriteDescriptorSet w[2] = {};
    for (uint32_t i = 0; i < 2; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].descriptorCount = 1;
        w[i].pBufferInfo = &read[i];
    }
    w[0].dstBinding = kStandInConstantsBinding;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[1].dstBinding = kStandInVertexBinding;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkCommandBuffer cmd = Cmd();
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, w);
    constexpr VkStencilFaceFlags faces = VK_STENCIL_FACE_FRONT_AND_BACK;
    vkCmdSetCullMode(cmd, k.cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(cmd, k.ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    vkCmdSetDepthTestEnable(cmd, k.zen);
    vkCmdSetDepthWriteEnable(cmd, k.zwrite);
    vkCmdSetDepthCompareOp(cmd, ReversedCmp(k.zfunc));
    vkCmdSetStencilTestEnable(cmd, k.sten);
    vkCmdSetStencilOp(cmd, faces, StencilOp(k.sfail), StencilOp(k.spass), StencilOp(k.szfail), Cmp(k.sfunc));
    vkCmdSetStencilCompareMask(cmd, faces, k.smask);
    vkCmdSetStencilWriteMask(cmd, faces, k.swmask);
    vkCmdSetDepthBiasEnable(cmd, k.zbias || k.zslope);
    vkCmdSetDepthBias(cmd, float(k.zbias), 0, k.zslope);
    return true;
}

bool VulkanBackend::BindVertexBuffers(const Assembled& a) {
    VkBuffer bufs[16];
    VkDeviceSize offsets[16];
    VkDeviceSize strides[16];
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        Alloc vb = Upload(b.bytes, 16);
        if (!vb.cpu) return false;
        std::memcpy(vb.cpu, b.src, b.bytes);
        bufs[i] = vb.buffer;
        offsets[i] = vb.offset;
        strides[i] = b.stride;
    }
    if (a.buffer_count) vkCmdBindVertexBuffers2(Cmd(), 0, a.buffer_count, bufs, offsets, nullptr, strides);
    return true;
}

void VulkanBackend::DrawGeometry(const Assembled& a) {
    VkPrimitiveTopology topology = Topology(a);
    if (!binds_.assembly || topology != binds_.topology) vkCmdSetPrimitiveTopology(Cmd(), topology);
    binds_.assembly = true;
    binds_.topology = topology;
    if (!a.index_count) {
        vkCmdDraw(Cmd(), a.draw_count, 1, 0, 0);
        return;
    }
    uint32_t ibytes = a.index_count * (a.index16 ? 2 : 4);
    Alloc ib = Upload(ibytes, 4);
    if (!ib.cpu) return;
    std::memcpy(ib.cpu, a.index_src, ibytes);
    vkCmdBindIndexBuffer(Cmd(), ib.buffer, ib.offset, a.index16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(Cmd(), a.index_count, 1, 0, a.base_vertex, 0);
}

void VulkanBackend::Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) {
    if (SpriteOnStage3(s, prim)) {
        Draw(SpriteStageZero(s), prim, start, count, indices);
        return;
    }
    PerfScope perf_draw{g_perf.draw};
    g_perf.draws++;
    if (diag::NoDrawReuse()) {
        binds_ = {};
        last_vsc_at_ = {};
        last_dc_at_ = {};
    }
    if (cap_.file) CapStep(s.rt);
    if (DepthCopy(s)) return;
    Assembled& a = asm_;
    {
        PerfScope perf_assemble{g_perf.assemble};
        if (!Assemble(s, prim, start, count, indices, a)) return;
    }
    g_perf.verts += a.vertex_count;
    g_perf.raw += a.vertices.empty();
#if !defined(_WIN32)
    if (a.topology == Topology::Points && !geometry_) {
        LOG_FIRST(1, "vulkan: the device has no geometry shaders, points are not drawn");
        return;
    }
#endif
    // a level's first frame may draw everything once: past the ring every upload would be a buffer of its own
    if (CurrentFrame().used > kUploadSize - kUploadReserve) Submit(true);
    if (!BindTargets(s)) return;

    // vertex shader
    DrawShaders sh = ClassifyShaders(s, a, count);
    if (sh.prog) EnsureProgramHash(s);
    sh.vkey = VertexKey(s, a, sh);
    EnsureVertexShader(s, a, sh);

    // stage textures, then the pixel shader made for them
    DrawTextures stages;
    if (!BindStageTexturesAndTargets(s, stages)) return;
    PixelKey pk = MakePixelKey(s, stages.info);
    pk.quad = sh.quad;
    sh.pkey = Hash(&pk, sizeof(pk));
    EnsurePixelShader(pk, sh);

    // pipeline
    PsoKey k;
    BuildPipelineKey(s, a, sh.vh, sh.ph, k);
    k.sprite = sh.sprite;
    StandInDraw stand_in;
    VkPipeline pipeline = EnsurePipeline(s, a, sh, pk, k, stand_in);
    if (!pipeline) return;

    // constants, texture views and samplers, then the draw in its targets' instance
    GuestExtent size;
    SurfaceSize(bound_rt_ ? s.rt : s.zs, size.w, size.h);
    size.pad = (bound_rt_ ? bound_rt_ : bound_ds_)->pad;
    DrawConstants c{};
    Bindings b{};
    if (!UploadConstants(s, sh, k, stages, size, c, b)) return;
    if (cap_.file) {
        WriteDrawLine(cap_, s, {prim, count, bound_ds_ ? s.zs.data : 0}, k, c);
        CaptureTextures(s, stages);
        EndDrawLine(cap_, s, a, count, c);
        CaptureShaders(cap_, s, a, sh, pk);
    }
    SetTextureViewsAndSamplers(s, a, stages, b);
    BeginRendering(bound_rt_ ? &bound_rt_->img : nullptr, bound_ds_ ? &bound_ds_->img : nullptr);
    if (pipeline != binds_.pipeline) vkCmdBindPipeline(Cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    binds_.pipeline = pipeline;
    PushBindings(b);
    if (!(stand_in.used ? SetStandIn(stand_in, a, k) : BindVertexBuffers(a))) return;
    SetViewportScissor(s, size.w);
    SetBlendFactorStencilRef(s);

    // geometry, counted while the title runs a visibility test
    uint32_t query = BeginCountedDraw(s);
    DrawGeometry(a);
    EndCountedDraw(query);
}

// a draw while the title counts visible pixels gets an occlusion query of its own, kNoQuery otherwise; a query
// the GPU has not run since its last use leaves the draw uncounted
uint32_t VulkanBackend::BeginCountedDraw(const State& s) {
    if (!s.simple[kMCountEnable >> 2] || !query_pool_) return kNoQuery;
    uint32_t query = query_next_ % kQueries;
    if (query_value_[query] > Completed()) return kNoQuery;
    query_next_++;
    // the reset runs with the uploads, before the frame's commands
    vkCmdResetQueryPool(CurrentFrame().upload, query_pool_, query, 1);
    vkCmdBeginQuery(Cmd(), query_pool_, query, precise_ ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    query_value_[query] = value_ + 1;  // the next Submit signals it
    return query;
}

void VulkanBackend::EndCountedDraw(uint32_t query) {
    if (query == kNoQuery) return;
    vkCmdEndQuery(Cmd(), query_pool_, query);
    counted_.push_back({query, SamplesPerPixel()});
}

// the console counts its own pixels: the bound target's scale comes out
float VulkanBackend::SamplesPerPixel() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw || !t->gh) return 1;
    return float(t->w) * float(t->h) / (float(t->gw + 2 * t->pad) * float(t->gh));
}

// reports whose queries the GPU has finished, in order, written as the console's GPU writes them: time, count, then 0
// for done
void VulkanBackend::DeliverReports() {
    constexpr uint32_t kTime = 0;
    constexpr uint32_t kTimeHigh = 4;
    constexpr uint32_t kCount = 8;
    constexpr uint32_t kStatus = 12;
    uint64_t done = Completed();
    while (!reports_.empty()) {
        const Report& r = reports_.front();
        double pixels = 0;
        for (const Query& q : r.queries) {
            uint64_t n = 0;
            if (query_value_[q.index] > done) return;
            VkResult got = vkGetQueryPoolResults(device_, query_pool_, q.index, 1, sizeof(n), &n, sizeof(n),
                                                 VK_QUERY_RESULT_64_BIT);
            if (got != VK_SUCCESS) return;
            pixels += double(n) / q.samples_per_pixel;
        }
        kernel::W32(r.va + kTime, uint32_t(presents_));
        kernel::W32(r.va + kTimeHigh, 0);
        kernel::W32(r.va + kCount, uint32_t(std::lround(pixels)));
        std::atomic_thread_fence(std::memory_order_release);
        kernel::W32(r.va + kStatus, 0);
        reports_.pop_front();
    }
}

// rs: the rects buffer, reused across targets; the instance drawing to t clears it, else one of its own
void VulkanBackend::ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<RECT>& rs) {
    rs.clear();
    if (c.count && c.rects) {
        for (uint32_t i = 0; i < c.count; i++) {
            int32_t r[4];
            std::memcpy(r, c.rects + size_t(i) * sizeof(r), sizeof(r));
            rs.push_back(ScaledRect(t, r[0], r[1], r[2], r[3]));
        }
    } else {
        const auto& v = s.viewport;
        rs.push_back(ScaledRect(t, int(v.x), int(v.y), int(v.x + v.w), int(v.y + v.h)));
    }
    float col[4] = {};
    uint8_t mask = 0;
    if (!t.depth) {
        // pixels the CPU wrote before this clear go in first, a later upload would paint over the clear
        if (LatchCpuWrite(t)) UploadTarget(t, s.rt);
        Color(c.color, col);
        for (int i = 0; t.range != 1 && i < 3; i++) col[i] /= t.range;
        // D3DCLEAR_TARGET_R/G/B/A are bits 4 to 7, Vulkan's colour write mask has the same order
        mask = uint8_t((c.flags & kClearTarget) >> 4);
    }
    std::vector<VkClearRect> cr;
    for (const RECT& r : rs) {
        if (r.right > r.left && r.bottom > r.top) cr.push_back({Rect(r), 0, 1});
    }
    t.drawn = true;
    if (cr.empty()) return;
    if (!t.depth && mask != kAllChannels) {
        ClearChannels(t, col, mask, cr);
        return;
    }
    VkClearAttachment ca{};
    if (t.depth) {
        ca.aspectMask = ((c.flags & kClearZ) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                        ((c.flags & kClearStencil) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        ca.clearValue.depthStencil = {1 - std::clamp(c.z, 0.0f, 1.0f), c.stencil & 0xFF};
    } else {
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::memcpy(ca.clearValue.color.float32, col, sizeof(col));
    }
    bool open = rendering_ && (open_color_ == &t.img || open_depth_ == &t.img);
    if (!open) BeginRendering(t.depth ? nullptr : &t.img, t.depth ? &t.img : nullptr);
    vkCmdClearAttachments(Cmd(), 1, &ca, uint32_t(cr.size()), cr.data());
}

// a quad per rect, scissored to it, writing only the channels in mask
void VulkanBackend::ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<VkClearRect>& cr) {
    VkPipeline p = Finish(*EnsurePass({kClearHlsl, "vs", "psmain", t.img.format, false, mask}));
    if (!p) return;
    BeginRendering(&t.img, nullptr);
    SetViewport(0, 0, float(t.w), float(t.h));
    const VkImageView none[kStages] = {};
    for (const VkClearRect& r : cr) {
        vkCmdSetScissor(Cmd(), 0, 1, &r.rect);
        DrawFullScreen(p, col, 4 * sizeof(float), none);
    }
}

void VulkanBackend::Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color,
                          float z, uint32_t stencil) {
    PerfScope perf_clear{g_perf.clear};
    if (cap_.file) {
        CapStep(s.rt);
        fprintf(cap_.file, "%04u clear rt %08X ds %08X flags %X color %08X z %.3f\n", cap_.i++, s.rt.data, s.zs.data,
                flags, color, z);
    }
    Target* rt = (flags & kClearTarget) ? EnsureTarget(s.rt, false) : nullptr;
    Target* ds = (flags & (kClearZ | kClearStencil)) ? EnsureTarget(s.zs, true) : nullptr;
    std::vector<RECT> rs;
    ClearArgs c{.count = count, .rects = rects, .flags = flags, .color = color, .z = z, .stencil = stencil};
    for (Target* t : {rt, ds}) {
        if (t) ClearTarget(*t, s, c, rs);
    }
}

// one Blit per rect: for formats or scales that differ
void VulkanBackend::CopyByDraw(Target& src_t, Target& dst_t, const CopyList& l) {
    Transition(src_t.img, kReadOnly);
    BeginRendering(&dst_t.img, nullptr);
    // the source in the guest pixels the rects use
    float gw = src_t.gw * l.kx;
    float gh = src_t.gh * l.ky;
    float src_scale = HostScale(src_t) / l.kx;
    float dst_scale = HostScale(dst_t);
    // the console's frame inside each target: a whole copy between two widened frames takes their side columns too
    float src_sides = SidesShare(src_t.gw, src_t.pad);
    float dst_pad = float(dst_t.pad);
    bool listed = l.count && l.src_rects;
    if (!listed && src_t.pad && src_t.pad == dst_t.pad) {
        gw += 2 * src_t.pad * l.kx;
        src_sides = 0;
        dst_pad = 0;
    }
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        float whole_w = std::min(gw, float(dst_t.gw + 2 * dst_t.pad) - 2 * dst_pad);
        float whole_h = std::min(gh, float(dst_t.gh));
        DrawnRect r{.x0 = 0, .y0 = 0, .x1 = whole_w, .y1 = whole_h};
        if (listed) r = ReadDrawnRect(l.src_rects, l.dst_points, i);
        if (r.x1 <= r.x0 || r.y1 <= r.y0) continue;
        float x = (r.dx + dst_pad) * dst_scale;
        float y = r.dy * dst_scale;
        float w = (r.x1 - r.x0) * dst_scale;
        float h = (r.y1 - r.y0) * dst_scale;
        // a Vulkan scissor starts inside the target
#ifdef _WIN32
        RECT scissor{std::max(LONG(x), 0L), std::max(LONG(y), 0L), std::min(LONG(x + w), LONG(dst_t.w)),
                     std::min(LONG(y + h), LONG(dst_t.h))};
#else
        RECT scissor{std::max(LONG(x), LONG(0)), std::max(LONG(y), LONG(0)), std::min(LONG(x + w), LONG(dst_t.w)),
                     std::min(LONG(y + h), LONG(dst_t.h))};
#endif
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) continue;
        SetViewport(x, y, w, h);
        SetScissor(scissor);
        float uv[4] = {r.x0 / gw * (1 - src_sides) + src_sides * 0.5f, r.y0 / gh, (r.x1 - r.x0) / gw * (1 - src_sides),
                       (r.y1 - r.y0) / gh};
        uint32_t taps = uint32_t(std::ceil(std::max(src_scale / dst_scale, 1.0f) - kTapsSlack));
        Blit(src_t.img.view, uv, {.alpha = true, .taps = taps, .mul = 1 / dst_t.range, .rtv = dst_t.fmt});
    }
    dst_t.drawn = true;
}

// one image copy per rect, clamped to both targets
void VulkanBackend::CopyByRegion(Target& src_t, Target& dst_t, const CopyList& l) {
    Transition(src_t.img, kCopySource);
    Transition(dst_t.img, kCopyDest);
    EndRendering();
    float dst_scale = HostScale(dst_t);
    // host columns left of the console's frame in each target; a whole copy between two widened frames takes them too
    uint32_t src_left = ScaleUnsigned(int32_t(src_t.pad), dst_scale);
    uint32_t dst_left = ScaleUnsigned(int32_t(dst_t.pad), dst_scale);
    bool listed = l.count && l.src_rects;
    if (!listed && src_t.pad == dst_t.pad) src_left = dst_left = 0;
    uint32_t n = listed ? l.count : 1;
    std::vector<VkImageCopy> regions;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t left = src_left;
        uint32_t top = 0;
        uint32_t right = src_left + std::min(src_t.w - 2 * src_left, dst_t.w - 2 * dst_left);
        uint32_t bottom = std::min(src_t.h, dst_t.h);
        uint32_t dx = dst_left;
        uint32_t dy = 0;
        if (listed) {
            GuestRect r = ReadGuestRect(l.src_rects, i);
            left = ScaleUnsigned(r.left, dst_scale) + src_left;
            top = ScaleUnsigned(r.top, dst_scale);
            right = std::min(ScaleUnsigned(r.right, dst_scale) + src_left, src_t.w);
            bottom = std::min(ScaleUnsigned(r.bottom, dst_scale), src_t.h);
            dx = left - src_left + dst_left;
            dy = top;
            if (l.dst_points) {
                GuestPoint p = ReadGuestPoint(l.dst_points, i);
                dx = ScaleUnsigned(p.x, dst_scale) + dst_left;
                dy = ScaleUnsigned(p.y, dst_scale);
            }
        }
        if (right <= left || bottom <= top || dx >= dst_t.w || dy >= dst_t.h) continue;
        right = std::min(right, left + dst_t.w - dx);
        bottom = std::min(bottom, top + dst_t.h - dy);
        VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions.push_back({layer, {int32_t(left), int32_t(top), 0}, layer, {int32_t(dx), int32_t(dy), 0},
                           {right - left, bottom - top, 1}});
    }
    if (!regions.empty()) {
        vkCmdCopyImage(Cmd(), src_t.img.image, kCopySource, dst_t.img.image, kCopyDest, uint32_t(regions.size()),
                       regions.data());
    }
    dst_t.drawn = true;
}

void VulkanBackend::Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects,
                         uint32_t dst_points, float src_kx, float src_ky) {
    PerfScope perf_copy{g_perf.copy};
    Target* src_t = FindTarget(src, false);
    if (cap_.file) {
        const char* from = "memory";
        if (src_t) from = src_t->drawn ? "target" : "idle target";
        fprintf(cap_.file, "%04u copy %08X %s to %08X\n", cap_.i++, src.data, from, dst.data);
    }
    // pixels the CPU made: the copy happens in memory, textures and targets pick it up from there
    if (!src_t || !src_t->drawn) {
        if (CopySurfaceMemory(src, dst, count, src_rects, dst_points)) {
            if (Target* dst_t = FindTarget(dst, false)) UploadTarget(*dst_t, dst);
        }
        return;
    }
    Target* dst_t = EnsureTarget(dst, false);
    if (!dst_t || src_t == dst_t) return;
    CopyList l{.count = count, .src_rects = src_rects, .dst_points = dst_points, .kx = src_kx, .ky = src_ky};
    if (src_t->fmt != dst_t->fmt || src_kx != 1 || src_ky != 1) {
        // formats or scales differ: drawn across
        CopyByDraw(*src_t, *dst_t, l);
        return;
    }
    CopyByRegion(*src_t, *dst_t, l);
    if (cap_.file) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_copy_%08X", cap_.i, dst_t->data);
        CapSave(*dst_t, name);
    }
}

void VulkanBackend::SendFrame(Target* t) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    bool read = t && ReadTarget(*t, px, w, h);
    bridge::DeliverFrame(std::move(px), read ? w : 0, read ? h : 0);
}

void VulkanBackend::FinishCapture(const Surface& front) {
    CapStep(Surface{});
    if (Target* f = FindTarget(front, false)) CapSave(*f, "final");
    for (const CapTex& t : cap_tex_) {
        auto it = textures_.find(t.key);
        if (it == textures_.end()) continue;
        Tex& drawn = it->second.swap ? *it->second.swap : it->second;
        char name[32];
        snprintf(name, sizeof(name), "tex_%08X", t.data);
        CapSave(drawn.img, t.w, t.h, 1, name);
    }
    fclose(cap_.file);
    cap_.file = nullptr;
    cap_tex_.clear();
    present_capture_pending_ = diag::CapturePresent();
    LOGR("vulkan: frame captured to %s", cap_.dir.string().c_str());
}

// a factory made before Windows HDR was switched no longer tells
void VulkanBackend::DetectHdr() {
#ifdef _WIN32
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(app::Window()), MONITOR_DEFAULTTONEAREST);
    if (factory_ && mon == hdr_mon_ && factory_->IsCurrent()) return;
    hdr_mon_ = mon;
    if (!factory_ || !factory_->IsCurrent()) {
        factory_.Reset();
        CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_));
    }
    DXGI_OUTPUT_DESC1 desc{};
    bool found = factory_ && FindOutput(factory_.Get(), mon, desc);
    hdr_display_ = found && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    paper_nits_ = SdrWhiteNits(mon);
    LOGR("Display HDR: %s, SDR white %.0f nits", hdr_display_ ? "on" : "off", paper_nits_);
#endif
}

void VulkanBackend::ResizeSwap() {
    RECT rc;
    GetClientRect(static_cast<HWND>(app::Window()), &rc);
    uint32_t w = uint32_t(std::max<LONG>(rc.right - rc.left, 0));
    uint32_t h = uint32_t(std::max<LONG>(rc.bottom - rc.top, 0));
    bool vsync = app::Get().vsync;
    minimized_ = !w || !h;
    if (minimized_) return;
#ifdef _WIN32
    bool same = w == bb_w_ && h == bb_h_ && vsync == vsync_ && hdr_display_ == hdr_want_;
#else
    // The surface's extent can differ from SDL's pixel size, so a resize is a change of what SDL said last time.
    bool same = w == window_w_ && h == window_h_ && vsync == vsync_;
#endif
    if (swapchain_ && !swap_stale_ && same) return;
    CreateSwapChain(w, h, vsync, hdr_display_);
}

// the old swap chain goes once the GPU is idle; hdr: HDR10 where the window can show it, else SDR
bool VulkanBackend::CreateSwapChain(uint32_t w, uint32_t h, bool vsync, bool hdr) {
    vkDeviceWaitIdle(device_);
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!extent.width || !extent.height) {
        minimized_ = true;
        return false;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, formats.data());
    auto has = [&](VkFormat format, VkColorSpaceKHR space) {
        auto match = [&](const VkSurfaceFormatKHR& f) { return f.format == format && f.colorSpace == space; };
        return std::any_of(formats.begin(), formats.end(), match);
    };
    VkFormat hdr_format = Vk(kHdr10Format);
    bool hdr10 = hdr && colorspace_ext_ && has(hdr_format, VK_COLOR_SPACE_HDR10_ST2084_EXT);
    if (!hdr10 && !has(kSwapFormat, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)) {
        LOGE("vulkan: the window can't show BGRA");
        return false;
    }
    VkFormat format = hdr10 ? hdr_format : kSwapFormat;
    // on screen, queued, drawing and recording: GPU bound, Acquire never waits for a vblank flip
    uint32_t images = std::max(caps.minImageCount + 1, 4u);
    if (caps.maxImageCount) images = std::min(images, caps.maxImageCount);
    VkCompositeAlphaFlagBitsKHR composite = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & composite)) {
        composite = VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    }
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = images;
    ci.imageFormat = format;
    ci.imageColorSpace = hdr10 ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = composite;
    ci.presentMode = PresentMode(vsync);
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain_;
    VkSwapchainKHR fresh = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(device_, &ci, nullptr, &fresh) != VK_SUCCESS) {
        LOGE("vulkan: no swap chain");
        return false;
    }
    DestroySwapImages();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = fresh;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    std::vector<VkImage> raw(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, raw.data());
    for (VkImage image : raw) {
        Image i;
        i.image = image;
        i.format = format;
        i.w = extent.width;
        i.h = extent.height;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(device_, &vi, nullptr, &i.view);
        swap_images_.push_back(i);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s = VK_NULL_HANDLE;
        vkCreateSemaphore(device_, &si, nullptr, &s);
        rendered_.push_back(s);
    }
    bb_w_ = extent.width;
    bb_h_ = extent.height;
#if !defined(_WIN32)
    window_w_ = w;
    window_h_ = h;
#endif
    vsync_ = vsync;
    hdr_want_ = hdr;
    hdr_out_ = hdr10;
    swap_stale_ = false;
    LOGR("vulkan: swap chain %ux%u, %u images, present mode %d", bb_w_, bb_h_, n, int(ci.presentMode));
    return true;
}

// tearing without vertical sync where the display allows it
VkPresentModeKHR VulkanBackend::PresentMode(bool vsync) {
    if (vsync) return VK_PRESENT_MODE_FIFO_KHR;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, modes.data());
    for (VkPresentModeKHR m : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR}) {
        if (std::find(modes.begin(), modes.end(), m) != modes.end()) return m;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

void VulkanBackend::DestroySwapImages() {
    for (Image& i : swap_images_) vkDestroyImageView(device_, i.view, nullptr);
    swap_images_.clear();
    for (VkSemaphore s : rendered_) vkDestroySemaphore(device_, s, nullptr);
    rendered_.clear();
}

void VulkanBackend::UploadGammaRamp() {
    constexpr uint32_t kRampBytes = 256 * 4;  // one BGRA texel per ramp entry
    ramp_dirty_ = false;
    Alloc a = Upload(kRampBytes, 16);
    if (!a.cpu) return;
    bool identity = true;
    for (int i = 0; i < 256; i++) {
        uint8_t* p = a.cpu + i * 4;
        p[0] = ramp_[kRampBlue + i];
        p[1] = ramp_[kRampGreen + i];
        p[2] = ramp_[kRampRed + i];
        p[3] = 255;
        identity &= ramp_[kRampRed + i] == i && ramp_[kRampGreen + i] == i && ramp_[kRampBlue + i] == i;
    }
    gamma_ = !identity;
    UploadTransition(lut_, kCopyDest);
    VkBufferImageCopy c{a.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {256, 1, 1}};
    vkCmdCopyBufferToImage(CurrentFrame().upload, a.buffer, lut_.image, kCopyDest, 1, &c);
    UploadTransition(lut_, kReadOnly);
}

// false when the swap chain is out of date: made again at the next present, this frame not shown
bool VulkanBackend::Acquire(VkSemaphore acquired, uint32_t& index) {
    VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) swap_stale_ = true;
    if (r == VK_ERROR_DEVICE_LOST) lost_ = true;
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}

void VulkanBackend::DrawFrame(Target* t, uint32_t index) {
    if (t) Transition(t->img, kReadOnly);
    Image& bb = swap_images_[index];
    // what the image held is not kept
    bb.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (hdr_out_) {
        present_capture_pending_ = false;
        // without its targets an HDR10 swap chain image stays black
        if (EnsureOutTargets()) {
            DrawHdr10Frame(t, bb);
        } else {
            ClearImage(bb);
        }
        Transition(bb, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        return;
    }
    Image readable_frame;
    bool save = present_capture_pending_ && CreateImage({kSwapFormat, bb_w_, bb_h_, kColorUsage}, readable_frame);
    present_capture_pending_ = false;
    BeginRendering(save ? &readable_frame : &bb, nullptr);
    VkClearAttachment black{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
    black.clearValue.color.float32[3] = 1;
    VkClearRect all{{{0, 0}, {bb_w_, bb_h_}}, 0, 1};
    vkCmdClearAttachments(Cmd(), 1, &black, 1, &all);
    if (t) BlitFrame(*t);
    RenderUi();
    if (save) {
        std::vector<uint8_t> px;
        if (ReadBack(readable_frame, bb_w_, bb_h_, px)) WriteBmp(cap_, "present", px, bb_w_, bb_h_);
        Transition(readable_frame, kReadOnly);
        SetBlitTarget(bb);
        const float whole[4] = {0, 0, 1, 1};
        Blit(readable_frame.view, whole);
        Retire(readable_frame);
    }
    Transition(bb, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

// the frame and the panel targets at the swap chain's size
bool VulkanBackend::EnsureOutTargets() {
    if (out_[1].image && out_[1].w == bb_w_ && out_[1].h == bb_h_) return true;
    for (Image& o : out_) {
        Retire(o);
        if (!CreateImage({kSwapFormat, bb_w_, bb_h_, kColorUsage}, o)) return false;
    }
    return true;
}

// the frame and the panel each into a target of their own, then both into the swap chain image at SDR white
void VulkanBackend::DrawHdr10Frame(Target* t, Image& bb) {
    VkPipeline p = Finish(*EnsurePass({kSdrHdr10Hlsl, "vs", "psmain", bb.format}));
    if (!p) return;
    for (Image& o : out_) ClearImage(o);
    SetBlitTarget(out_[0]);
    if (t) BlitFrame(*t);
    SetBlitTarget(out_[1]);
    RenderUi();
    Transition(out_[0], kReadOnly);
    Transition(out_[1], kReadOnly);
    SetBlitTarget(bb);
    const VkImageView views[kStages] = {out_[0].view, out_[1].view};
    float c[4] = {paper_nits_};
    DrawFullScreen(p, c, sizeof(c), views);
}

void VulkanBackend::BlitFrame(Target& t) {
    float aspect = app::TargetAspect();
    float w = float(bb_w_);
    float h = float(bb_h_);
    float vw = std::min(w, h * aspect);
    float vh = vw / aspect;
    // only the rows the title draws into: uv is origin and size
    float v0 = 0.0f, dv = 1.0f;
    if (app::kGame.picture_height && guest_h_) {
        v0 = float(app::kGame.picture_top) / float(guest_h_);
        dv = float(app::kGame.picture_height) / float(guest_h_);
    }
    float uv[4] = {0, v0, 1, dv};
    SetViewport((w - vw) / 2, (h - vh) / 2, vw, vh);
    SetScissor({0, 0, LONG(bb_w_), LONG(bb_h_)});
    Blit(t.img.view, uv, {.gamma = gamma_});
}

void VulkanBackend::RenderUi() {
    std::lock_guard lock(app::UiLock());
    ImGui_ImplVulkan_NewFrame();
#ifdef _WIN32
    ImGui_ImplWin32_NewFrame();
#else
    ImGui_ImplSDL3_NewFrame();
#endif
    ImGui::NewFrame();
    if (app::kGame.ui) app::kGame.ui(fps_);
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), Cmd());
    binds_ = {};
}

void VulkanBackend::PresentImage(uint32_t index) {
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    VkResult r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) swap_stale_ = true;
    if (r == VK_ERROR_DEVICE_LOST) lost_ = true;
}

// the frame slot after the GPU is done with what it held three presents ago
void VulkanBackend::ResetFrame() {
    Frame& f = CurrentFrame();
    WaitValue(f.value);
    RecycleFrame(f);
}

void VulkanBackend::ReleaseOldTextures() {
    constexpr uint64_t kSweepEvery = 60;    // presents between sweeps
    constexpr size_t kTexturesKept = 2048;  // no sweep below this many
    constexpr uint64_t kIdleFrames = 600;
    // textures unused for ten seconds go, levels stream theirs in and out
    if (presents_ % kSweepEvery != 0 || textures_.size() <= kTexturesKept) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->second.frame + kIdleFrames < presents_) {
            Retire(it->second.img);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }
}

void VulkanBackend::CountFps() {
    fps_n_++;
    auto now = std::chrono::steady_clock::now();
    double el = std::chrono::duration<double>(now - fps_t_).count();
    if (el >= 0.5) {
        fps_ = fps_n_ / el;
        fps_n_ = 0;
        fps_t_ = now;
    }
}

void VulkanBackend::Present(const Surface& front) {
    PerfScope perf_present{g_perf.present};
    RequestTimedCapture(presents_);
    if (cap_.file) {
        FinishCapture(front);
    } else if (g_capture.exchange(false) && CaptureOn()) {
        StartCapture(cap_);
    }
    DetectHdr();
    ResizeSwap();
    Target* t = EnsureTarget(front, false);
    if (t && LatchCpuWrite(*t)) UploadTarget(*t, front);
    if (bridge::FrameWanted()) SendFrame(t);
    if (ramp_dirty_) UploadGammaRamp();
    Frame& f = CurrentFrame();
    uint32_t index = 0;
    auto perf_swap = PerfClock::now();
    bool show = !minimized_ && swapchain_ && Acquire(f.acquired, index);
    g_perf.swap += PerfMs(perf_swap);
    if (show) DrawFrame(t, index);
    Presenting p{f.acquired, show ? rendered_[index] : VK_NULL_HANDLE};
    Submit(false, show ? &p : nullptr);
    present_value_[presents_ % (kFrames + 1)].store(value_);
    if (show) {
        perf_swap = PerfClock::now();
        PresentImage(index);
        g_perf.swap += PerfMs(perf_swap);
    }

    DeliverReports();
    presents_++;
    presents_seen_.store(presents_);
    frame_++;
    ResetFrame();
    ReleaseOldTextures();
    CountFps();
    if (diag::Perf()) {
        uint64_t compiled = spirv_compiled_;
        g_perf.shaders += compiled - std::exchange(perf_compiled_, compiled);
        LogPerf();
    }
    bool quiet = std::chrono::steady_clock::now() - last_pipeline_.load() >= kPipelineQuiet;
    if (new_pipelines_ && !pipeline_write_failed_ && quiet && builds_->Idle())
        builds_->Add([this] { SavePipelineCache(); });
    ApplySettings();
}

// the slot is not reused before the caller's wait: the title runs at most one present ahead
void VulkanBackend::WaitGpuFrame(uint64_t n) { WaitValue(present_value_[n % (kFrames + 1)].load()); }

void VulkanBackend::ApplySettings() {
    if (texturedumper::Update()) ReleasePackTextures();
    float want = app::RenderScale(guest_h_);
    float widen = app::AspectWiden();
    if (std::fabs(want - scale_) <= 1e-4f && std::fabs(widen - widen_) <= 1e-4f) return;
    ReleaseTargets();
    scale_ = want;
    widen_ = widen;
}

// filters src into down, a w x h BGRA image made on first use, left as a copy source
bool VulkanBackend::Shrink(Image& src, Image& down, uint32_t w, uint32_t h, const ShrinkOptions& o) {
    g_perf.shrinks++;
    if (!down.image && !CreateImage({kSwapFormat, w, h, kColorUsage}, down)) return false;
    Transition(src, kReadOnly);
    SetBlitTarget(down);
    float uv[4] = {o.u0, 0, o.du, 1};
    Blit(src.view, uv, {.alpha = true, .taps = o.taps, .mul = o.mul});
    Transition(down, kCopySource);
    return true;
}

// the target as a guest sized BGRA copy source: itself, or down holding it shrunk; null on failure
Image* VulkanBackend::PrepareCopySource(Target& t, Image& down) {
    if (t.w != t.gw || t.h != t.gh || t.pad || t.fmt != kBgra) {
        // the title reads the console's frame, without the side columns of a widened target
        float sides = SidesShare(t.gw, t.pad);
        return Shrink(t.img, down, t.gw, t.gh, {.u0 = sides * 0.5f, .du = 1 - sides}) ? &down : nullptr;
    }
    Transition(t.img, kCopySource);
    return &t.img;
}

// rows packed, then made visible to the CPU for when the submit is done
void VulkanBackend::CopyToBuffer(Image& src, const Buffer& b, uint32_t w, uint32_t h) {
    Transition(src, kCopySource);
    EndRendering();
    VkBufferImageCopy c{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(Cmd(), src.image, kCopySource, b.buffer, 1, &c);
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(Cmd(), &di);
}

// a BGRA copy source to the CPU, rows packed; waits for the GPU
bool VulkanBackend::ReadBack(Image& src, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    Buffer rb;
    if (!CreateBuffer(uint64_t(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHostRead, rb)) return false;
    CopyToBuffer(src, rb, w, h);
    Flush();
    out.assign(rb.mem.map, rb.mem.map + size_t(w) * h * 4);
    DestroyBuffer(rb);
    return true;
}

// the CPU reads a surface the GPU drew: bring the pixels back
void VulkanBackend::Sync(uint32_t data, uint32_t) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || !it->second.drawn || TargetStale(data)) return;
    PerfScope perf_sync{g_perf.sync};
    g_perf.syncs++;
    Target& t = it->second;
    Image down;
    Image* src = PrepareCopySource(t, down);
    std::vector<uint8_t> px;
    bool read = src && ReadBack(*src, t.gw, t.gh, px);
    Retire(down);
    if (!read) return;
    // color targets are 32 bit linear in guest memory, the pitch rounds to 64 bytes
    uint32_t pitch = GuestPitch(t.gw);
    uint8_t* guest = static_cast<uint8_t*>(kernel::HostPtr(data));
    for (uint32_t y = 0; y < t.gh; y++) std::memcpy(guest + size_t(y) * pitch, &px[size_t(y) * t.gw * 4], t.gw * 4);
    t.read = std::move(px);
    t.drawn = false;
    t.sig = MemSig(t.data, t.bytes);
}

// A NOOVERWRITE lock: the console reads whatever the GPU has finished, so a surface locked every frame gets the newest
// finished copy (a frame or two old) and the CPU never waits on the GPU; one locked now and then still waits in Sync
void VulkanBackend::SyncLate(uint32_t data) {
    if (!DeliverLate(data)) Sync(data, 0);
    RecordLate(data);
}

bool VulkanBackend::DeliverLate(uint32_t data) {
    std::lock_guard lock(late_lock_);
    auto it = late_.find(data);
    if (it == late_.end()) return false;
    Late& l = it->second;
    uint64_t done = Completed();
    uint64_t now = presents_seen_.load();
    int best = -1;
    for (int i = 0; i < kFrames; i++) {
        bool finished = l.value[i] && l.value[i] <= done;
        bool recent = now - l.frame[i] <= uint64_t(kFrames) + 1;
        bool newest = best < 0 || l.value[i] > l.value[best];
        if (finished && recent && newest) best = i;
    }
    if (best < 0) return false;
    if (l.value[best] > l.delivered) {
        const uint8_t* p = l.rb[best].mem.map;
        uint32_t pitch = GuestPitch(l.gw);
        uint8_t* dst = static_cast<uint8_t*>(kernel::HostPtr(data));
        for (uint32_t y = 0; y < l.gh; y++) std::memcpy(dst + size_t(y) * pitch, p + size_t(y) * l.gw * 4, l.gw * 4);
        l.delivered = l.value[best];
    }
    return true;
}

// a slot set for another size: its buffers go with the frame
void VulkanBackend::ResetLate(Late& l, const Target& t) {
    for (Buffer& b : l.rb) Retire(b);
    Retire(l.down);
    l = Late{};
    l.gw = t.gw;
    l.gh = t.gh;
}

// src into the readback buffer of the slot, made on first use
void VulkanBackend::RecordLateCopy(Late& l, uint32_t slot, Image& src) {
    Buffer& rb = l.rb[slot];
    if (!rb.buffer && !CreateBuffer(uint64_t(l.gw) * l.gh * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kHostRead, rb)) {
        return;
    }
    CopyToBuffer(src, rb, l.gw, l.gh);
    l.value[slot] = value_ + 1;  // the next Submit signals it
    l.frame[slot] = presents_;
    l.next = (slot + 1) % kFrames;
}

void VulkanBackend::RecordLate(uint32_t data) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || TargetStale(data)) return;
    Target& t = it->second;
    PerfScope perf_sync{g_perf.sync};
    g_perf.lates++;
    // what DeliverLate or Sync left in guest memory is no CPU write to upload back
    t.sig = MemSig(t.data, t.bytes);
    t.read.clear();
    std::lock_guard lock(late_lock_);
    Late& l = late_[data];
    if (l.gw != t.gw || l.gh != t.gh) ResetLate(l, t);
    // a copy for a later lock, unless the GPU is a whole ring behind
    uint32_t slot = l.next;
    if (l.value[slot] > Completed()) return;
    Image* src = PrepareCopySource(t, l.down);
    if (src) RecordLateCopy(l, slot, *src);
}

// src shrunk to w x h, colour times mul, as name.bmp
void VulkanBackend::CapSave(Image& src, uint32_t w, uint32_t h, float mul, const char* name) {
    std::vector<uint8_t> px;
    if (ReadShrunk(src, w, h, mul, px)) WriteBmp(cap_, name, px, w, h);
}

void VulkanBackend::CapSave(Target& t, const char* name) {
    std::vector<uint8_t> px;
    uint32_t w, h;
    if (ReadTarget(t, px, w, h)) WriteBmp(cap_, name, px, w, h);
}

bool VulkanBackend::ReadShrunk(Image& src, uint32_t w, uint32_t h, float mul, std::vector<uint8_t>& px) {
    Image down;
    bool read = Shrink(src, down, w, h, {.mul = mul}) && ReadBack(down, w, h, px);
    Retire(down);
    return read;
}

bool VulkanBackend::ReadTarget(Target& t, std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) {
    w = t.gw + 2 * t.pad;
    h = t.gh;
    return ReadShrunk(t.img, w, h, t.depth ? 1 : t.range, px);
}

// the frame moves to another target: save the one it leaves
void VulkanBackend::CapStep(const Surface& rt) {
    uint32_t d = rt.header ? mem::VirtualFromPhysical(rt.data) : 0;
    if (d == cap_.rt) return;
    auto it = targets_.find(TargetMapKey(cap_.rt, false));
    if (cap_.rt && it != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X", cap_.i, cap_.rt);
        CapSave(it->second, name);
    }
    auto z = targets_.find(TargetMapKey(cap_.rt, true));
    if (cap_.rt && z != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X_z", cap_.i, cap_.rt);
        CapSave(z->second, name);
    }
    cap_.rt = d;
}

void VulkanBackend::SetGamma(const uint8_t* ramp) {
    std::memcpy(ramp_, ramp, sizeof(ramp_));
    ramp_dirty_ = true;
}

}  // namespace

std::unique_ptr<Backend> CreateVulkanBackend() { return std::make_unique<VulkanBackend>(); }

// a running Vulkan renderer answers it; else an instance of its own looks, its instance functions left loaded for the
// next renderer to load over
bool VulkanSupported() {
    static const bool supported = [] {
        if (g_started > 0) return true;
        uint32_t version = 0;
        if (!LoadVulkan() || vkEnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_3) {
            return false;
        }
        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        ai.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &ai;
#if defined(__APPLE__)
        // As in CreateInstance: without the flag the loader hides MoltenVK, and a loader without the extension
        // refuses the flag.
        const char* portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        uint32_t count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> available(count);
        vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
        if (HasExtension(available, portability)) {
            ci.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
            ci.enabledExtensionCount = 1;
            ci.ppEnabledExtensionNames = &portability;
        }
#endif
        VkInstance instance = VK_NULL_HANDLE;
        if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) return false;
        LoadInstanceFunctions(instance);
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> devices(n);
        vkEnumeratePhysicalDevices(instance, &n, devices.data());
        bool any = false;
        for (VkPhysicalDevice pd : devices) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(pd, &p);
            any |= Usable(pd, p);
        }
        vkDestroyInstance(instance, nullptr);
        LOGR("Vulkan: %s", any ? "supported" : "no device has what the renderer needs");
        return any;
    }();
    return supported;
}

}  // namespace gpu
