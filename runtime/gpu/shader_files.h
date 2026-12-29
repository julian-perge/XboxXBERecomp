#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace gpu {

struct ShaderFileKind {
    const char* folder;
    const char* extension;
    uint32_t file_magic;
    uint32_t code_magic;
};

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out);
bool WriteWholeFile(const std::filesystem::path& path, const void* head, size_t head_bytes, const void* data,
                    size_t bytes);
void RemoveStaleTempFiles(const std::filesystem::path& dir);

std::filesystem::path ShaderFile(const std::filesystem::path& cache_dir, const ShaderFileKind& kind, uint64_t key);
std::vector<uint8_t> ReadShaderFileOrEmpty(const std::filesystem::path& path, const ShaderFileKind& kind, uint64_t key);
void WriteShaderFile(const std::filesystem::path& path, const ShaderFileKind& kind, uint64_t key, const void* code,
                     size_t bytes);

}  // namespace gpu
