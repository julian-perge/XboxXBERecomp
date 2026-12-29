#include "gpu/shader_files.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>

#include "gpu/shaders.h"

namespace gpu {

namespace fs = std::filesystem;

namespace {

struct ShaderFileHead {
    uint32_t magic;
    uint32_t bytes;
    uint64_t key;
    uint64_t hash;
};

}  // namespace

bool ReadWholeFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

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

fs::path ShaderFile(const fs::path& cache_dir, const ShaderFileKind& kind, uint64_t key) {
    char name[24];
    std::snprintf(name, sizeof(name), "%016llx", (unsigned long long)key);
    return cache_dir / kind.folder / (std::string(name) + kind.extension);
}

std::vector<uint8_t> ReadShaderFileOrEmpty(const fs::path& path, const ShaderFileKind& kind, uint64_t key) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file) || file.size() < sizeof(ShaderFileHead) + sizeof(uint32_t)) return {};
    ShaderFileHead head;
    std::memcpy(&head, file.data(), sizeof(head));
    const uint8_t* code = file.data() + sizeof(head);
    size_t bytes = file.size() - sizeof(head);
    uint32_t first;
    std::memcpy(&first, code, sizeof(first));
    if (head.magic != kind.file_magic || head.key != key || head.bytes != bytes || first != kind.code_magic ||
        Hash(code, bytes) != head.hash)
        return {};
    return std::vector<uint8_t>(code, code + bytes);
}

void WriteShaderFile(const fs::path& path, const ShaderFileKind& kind, uint64_t key, const void* code, size_t bytes) {
    ShaderFileHead head{kind.file_magic, uint32_t(bytes), key, Hash(code, bytes)};
    WriteWholeFile(path, &head, sizeof(head), code, bytes);
}

}  // namespace gpu
