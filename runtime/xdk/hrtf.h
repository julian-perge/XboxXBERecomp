#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dsound {

class HrtfTables {
public:
    static constexpr size_t kRowBytes = 32;
    static constexpr size_t kPairBytes = 2 * kRowBytes;
    static constexpr size_t kRowsBytes = 1111 * kPairBytes;
    static constexpr size_t kIndexBytes = 61 * 31 * 2;
    static constexpr size_t kFullBytes = kRowsBytes + kIndexBytes;
    static constexpr size_t kLightOffset = 0x8340;
    static constexpr size_t kLightBytes = 61 * kPairBytes;

    explicit HrtfTables(std::span<const uint8_t> full = {}, std::span<const uint8_t> light = {})
        : full_(full.size() == kFullBytes ? full : std::span<const uint8_t>{}),
          light_(full_.empty() ? (light.size() == kLightBytes ? light : std::span<const uint8_t>{})
                               : full_.subspan(kLightOffset, kLightBytes)) {}

    static HrtfTables Find(std::span<const uint8_t> image) {
        auto full = FindTable(image, kFullBytes, 0x3ECD1771B1DDC4E4, 0x0AC05737923A7026);
        if (!full.empty()) return HrtfTables(full);
        return HrtfTables({}, FindTable(image, kLightBytes, 0x372DC36504578B8D, 0xFF34490BD95C2D9D));
    }

    const uint8_t* Pair(float side, float up, bool light, bool surround) const {
        if (!(side >= 0 && side <= 180 && std::abs(up) <= 90)) side = up = 0;
        if (light || full_.empty()) {
            if (light_.empty()) return nullptr;
            return light_.data() + (180 - Fold(Round(side, 3), surround)) / 3 * kPairBytes;
        }
        int height = Round(std::abs(up), 6);
        int step = height <= 30 ? 3 : height <= 60 ? 6 : 12;
        int azimuth = height == 90 ? 0 : Fold(Round(side, step), surround);
        int entry = azimuth / 3 * 31 + ((up < 0 ? -height : height) + 90) / 6;
        size_t index = kRowsBytes + entry * 2;
        size_t row = full_[index] | size_t(full_[index + 1]) << 8;
        size_t offset = row * kRowBytes;
        return offset <= kRowsBytes - kPairBytes ? full_.data() + offset : nullptr;
    }

private:
    static int Round(float degrees, int step) { return int(degrees + step / 2.0f) / step * step; }
    static int Fold(int azimuth, bool surround) { return surround && azimuth > 90 ? 180 - azimuth : azimuth; }

    static uint64_t Hash(std::span<const uint8_t> bytes) {
        uint64_t h = 0xCBF29CE484222325;
        for (uint8_t byte : bytes) h = (h ^ byte) * 0x100000001B3;
        return h;
    }

    static std::span<const uint8_t> FindTable(std::span<const uint8_t> image, size_t bytes, uint64_t first, uint64_t all) {
        if (image.size() < bytes) return {};
        for (size_t offset = 0; offset <= image.size() - bytes; offset += 4) {
            if (Hash(image.subspan(offset, kRowBytes)) != first) continue;
            auto candidate = image.subspan(offset, bytes);
            if (Hash(candidate) == all) return candidate;
        }
        return {};
    }

    std::span<const uint8_t> full_, light_;
};

class EarFilter {
public:
    static constexpr uint32_t kReach = 64;

    explicit EarFilter(const uint8_t* row) {
        if (!row) {
            taps_.back() = 1;
            return;
        }
        for (uint32_t k = 0; k < kTaps - 1; k++) taps_[kTaps - 1 - k] = Tap(row[k]);
        delay_ = std::min<uint32_t>(row[kTaps - 1], kReach - kTaps);
    }

    float Run(const float* latest) const {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        const float* samples = latest - delay_ - (kTaps - 1);
        std::array<float, 4> sum{};
        for (uint32_t k = 0; k < kTaps; k += 4) {
            for (uint32_t lane = 0; lane < sum.size(); lane++) {
                float product = taps_[k + lane] * samples[k + lane];
                sum[lane] += product;
            }
        }
        return sum[0] + sum[1] + sum[2] + sum[3];
    }

private:
    static float Tap(uint8_t bits) {
        int exponent = bits >> 4 & 7;
        int mantissa = bits & 15;
        int magnitude = exponent ? (16 + mantissa) << (exponent - 1) : mantissa;
        return float(bits & 0x80 ? -magnitude : magnitude) / 2048;
    }

    static constexpr uint32_t kTaps = 32;
    std::array<float, kTaps> taps_{};
    uint32_t delay_ = 0;
};

}
