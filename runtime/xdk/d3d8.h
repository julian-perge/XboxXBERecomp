#pragma once
#include <cstdint>
#include <mutex>

#include "gpu/state.h"

namespace d3d {

const gpu::State& State();
std::recursive_mutex& Lock();
uint32_t Presents();

}  // namespace d3d
