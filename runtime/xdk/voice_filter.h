#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dsound {

struct LowPass {
    float cutoff = 1;
    float damping = 1;
    float low = 0;
    float band = 0;

    void Set(uint32_t octaves, uint32_t one_over_q) {
        cutoff = std::exp2(std::min<float>(int16_t(octaves), 0) / 4096);
        damping = std::min(uint16_t(one_over_q) / 32768.0f, 1 / cutoff);
    }

    void Clear() { low = band = 0; }

    float Run(float x) {
        x += 1e-20f;
        band += cutoff * (x - low - damping * band);
        low += cutoff * band;
        return low;
    }
};

}
