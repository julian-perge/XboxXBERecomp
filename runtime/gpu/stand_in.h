#pragma once
#include <array>
#include <compare>
#include <cstdint>
#include <string>

#include "gpu/backend_common.h"

namespace gpu {

constexpr uint32_t kStandInConstantsBinding = 2;
constexpr uint32_t kStandInVertexBinding = 12;

struct StandInConstants {
    uint32_t vertex[4];
    uint32_t material[4];
    uint32_t coords[4];
    uint32_t inputs[16][4];
    uint32_t pixel[4];
    uint32_t textures[4];
    uint32_t combiners[8][4];
    uint32_t program[136][4];
};

enum class StageKind : uint8_t { Flat, Volume, Cube, Shadow };

struct StandInPixelKey {
    std::array<StageKind, 4> kinds{};
    bool discards = false;
    auto operator<=>(const StandInPixelKey&) const = default;
};

struct StandInStreams {
    uint32_t offset[16];
    uint32_t stride[16];
};

std::string StandInVertexHlsl();
std::string StandInPixelHlsl(const StandInPixelKey& key);
StandInPixelKey MakeStandInPixelKey(const PixelKey& pk);
bool FillStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                 const StandInStreams& streams, StandInConstants& out);

}  // namespace gpu
