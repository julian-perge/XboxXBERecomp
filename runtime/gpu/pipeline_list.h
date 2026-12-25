#pragma once
#include <cstddef>
#include <filesystem>
#include <vector>

#include "gpu/backend_common.h"

namespace gpu {

// The pipelines that the runs of a game drew with, in a file of its shader cache. A start makes them on threads, so
// they are ready before the title draws with them.

constexpr size_t kPipelinesListed = 1024;

// empty when there is no file or it is damaged
std::vector<PsoKey> ReadPipelineList(const std::filesystem::path& cache_dir);
void WritePipelineList(const std::filesystem::path& cache_dir, const std::vector<PsoKey>& keys);

// used, a run's pipelines in the order it first drew with them, then the ones of earlier runs that it did not need. The
// ones not needed for the longest time go past kPipelinesListed.
std::vector<PsoKey> MostRecentPipelines(const std::vector<PsoKey>& used, const std::vector<PsoKey>& earlier);

}  // namespace gpu
