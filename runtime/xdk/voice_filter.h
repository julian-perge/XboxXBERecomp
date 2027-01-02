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

inline uint32_t OnePoleCoefficient(int32_t hf, float reference) {
    hf = std::clamp(hf, -10000, 0);
    if (hf == 0) return 0;
    double power = float(std::exp2(3.321928f * double(float(hf * 2 * double(0.0005f)))));
    double c = std::cos(reference / 48000.0 * 6.28318548f);
    double root = std::sqrt((1 - c) * power * 2 - (1 - c * c) * power * power);
    return std::min(uint32_t(float((1 - power * c - root) / (1 - power) * 65536)), 0xFFFFu);
}

struct OnePole {
    float last = 0;

    float Run(float x, uint32_t coefficient) {
        x += 1e-20f;
        last = x + (last - x) * float(coefficient) / 65536;
        return last;
    }
};

}
