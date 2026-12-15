#pragma once
#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <vector>

#include "gpu/backend_common.h"

namespace gpu {

constexpr uint32_t kStandInConstantsBinding = 2;
constexpr uint32_t kStandInVertexBinding = 12;
constexpr uint32_t kStandInReadAhead = 4;

constexpr uint32_t kStandInSums = 12;

struct StandInFactor {
    float offset[4];
    float scale[2];
    float low[2];
};

struct StandInStage {
    uint32_t k[4];
    float offset[4];
    StandInFactor factors[4];
};

struct StandInConstants {
    uint32_t vertex[4];
    uint32_t material[4];
    uint32_t coords[4];
    uint32_t inputs[16][4];
    uint32_t pixel[4];
    uint32_t textures[4];
    StandInStage stages[kStandInSums + 2];
    uint32_t program[136][4];
};

enum class StageKind : uint8_t { Flat, Volume, Cube, Shadow };

struct StandInPixelKey {
    std::array<StageKind, 4> kinds{};
    bool discards = false;
    bool any = false;
    auto operator<=>(const StandInPixelKey&) const = default;
};

struct StandInKey {
    uint32_t topology = 0;
    uint32_t color_format = 0;
    bool depth = false;
    uint32_t write_mask = 0;
    bool blend = false;
    uint32_t src = 0;
    uint32_t dst = 0;
    uint32_t op = 0;
    StandInPixelKey pixel;
    auto operator<=>(const StandInKey&) const = default;
};

struct StandInStreams {
    uint32_t offset[16];
    uint32_t stride[16];
};

std::string StandInVertexHlsl();
std::string StandInPixelHlsl(const StandInPixelKey& key);
StandInPixelKey MakeStandInPixelKey(const PixelKey& pk);
StandInKey MakeStandInKey(const PsoKey& k, const StandInPixelKey& pixel);
std::vector<StandInKey> CommonStandIns();
bool FillStandIn(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                 const StandInStreams& streams, StandInConstants& out);

}  // namespace gpu
