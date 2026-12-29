#include "gpu/pipeline_list.h"

#include <cstdint>
#include <cstring>
#include <unordered_set>

#include "gpu/shader_files.h"
#include "gpu/shaders.h"

namespace gpu {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kKeysMagic = 0x314F5350;
constexpr ShaderFileKind kListFile{
    .folder = "", .extension = ".bin", .file_magic = 0x4C4F5350, .code_magic = kKeysMagic};

struct KeysHead {
    uint32_t magic = kKeysMagic;
    uint32_t key_bytes = sizeof(PsoKey);
};

fs::path ListPath(const fs::path& cache_dir) { return cache_dir / "d3d12-pipelines.bin"; }

}  // namespace

std::vector<PsoKey> ReadPipelineList(const fs::path& cache_dir) {
    std::vector<uint8_t> file = ReadShaderFileOrEmpty(ListPath(cache_dir), kListFile, 0);
    KeysHead head;
    if (file.size() < sizeof(head)) return {};
    std::memcpy(&head, file.data(), sizeof(head));
    size_t bytes = file.size() - sizeof(head);
    if (head.key_bytes != sizeof(PsoKey) || bytes % sizeof(PsoKey)) return {};
    std::vector<PsoKey> keys(bytes / sizeof(PsoKey));
    std::memcpy(keys.data(), file.data() + sizeof(head), bytes);
    return keys;
}

void WritePipelineList(const fs::path& cache_dir, const std::vector<PsoKey>& keys) {
    KeysHead head;
    std::vector<uint8_t> file(sizeof(head) + keys.size() * sizeof(PsoKey));
    std::memcpy(file.data(), &head, sizeof(head));
    std::memcpy(file.data() + sizeof(head), keys.data(), keys.size() * sizeof(PsoKey));
    WriteShaderFile(ListPath(cache_dir), kListFile, 0, file.data(), file.size());
}

std::vector<PsoKey> MostRecentPipelines(const std::vector<PsoKey>& used, const std::vector<PsoKey>& earlier) {
    std::vector<PsoKey> keys;
    std::unordered_set<uint64_t> listed;
    for (const std::vector<PsoKey>* from : {&used, &earlier}) {
        for (const PsoKey& k : *from) {
            if (keys.size() == kPipelinesListed) return keys;
            if (listed.insert(Hash(&k, sizeof(k))).second) keys.push_back(k);
        }
    }
    return keys;
}

}  // namespace gpu
