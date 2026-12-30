#include "app/title_image.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "xbe/xbe.h"

namespace app {

namespace {

uint32_t Color565(uint16_t c) {
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return (r * 255 / 31) | (g * 255 / 63) << 8 | (b * 255 / 31) << 16;
}

void PutBlockColors(const uint8_t* block, bool dxt1, uint32_t* rgba, const uint8_t* alpha) {
    uint16_t c0 = uint16_t(block[0] | block[1] << 8), c1 = uint16_t(block[2] | block[3] << 8);
    uint32_t colors[4] = {Color565(c0), Color565(c1), 0, 0};
    auto mix = [&](int a, int b, int wa, int wb, int div) {
        uint32_t out = 0;
        for (int s = 0; s < 24; s += 8)
            out |= ((((colors[a] >> s) & 255) * uint32_t(wa) + ((colors[b] >> s) & 255) * uint32_t(wb)) / uint32_t(div)) << s;
        return out;
    };
    bool four = !dxt1 || c0 > c1;
    colors[2] = four ? mix(0, 1, 2, 1, 3) : mix(0, 1, 1, 1, 2);
    colors[3] = four ? mix(0, 1, 1, 2, 3) : 0;
    uint32_t bits = uint32_t(block[4] | block[5] << 8 | block[6] << 16 | uint32_t(block[7]) << 24);
    for (int i = 0; i < 16; i++) {
        uint32_t index = (bits >> (i * 2)) & 3;
        uint32_t a = alpha ? alpha[i] : (dxt1 && !four && index == 3 ? 0 : 255);
        rgba[i] = colors[index] | a << 24;
    }
}

void Dxt5Alpha(const uint8_t* block, uint8_t* alpha) {
    uint8_t a[8] = {block[0], block[1]};
    if (a[0] > a[1])
        for (int i = 1; i < 7; i++) a[i + 1] = uint8_t(((7 - i) * a[0] + i * a[1]) / 7);
    else {
        for (int i = 1; i < 5; i++) a[i + 1] = uint8_t(((5 - i) * a[0] + i * a[1]) / 5);
        a[6] = 0;
        a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= uint64_t(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) alpha[i] = a[(bits >> (3 * i)) & 7];
}

uint32_t Swizzled(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    uint32_t offset = 0, bit = 0;
    for (uint32_t mask = 1; mask < width || mask < height; mask <<= 1) {
        if (mask < width) offset |= ((x & mask) ? 1u : 0u) << bit++;
        if (mask < height) offset |= ((y & mask) ? 1u : 0u) << bit++;
    }
    return offset;
}

}  // namespace

bool DecodeTitleImage(const std::vector<uint8_t>& file, Picture& out) {
    xbe::Image image;
    std::string error;
    if (!image.Parse(file, error)) return false;
    const xbe::Section* section = nullptr;
    for (const xbe::Section& s : image.sections)
        if (s.name == "$$XTIMAGE") section = &s;
    if (!section || size_t(section->raw) + section->rsize > file.size() || section->rsize < 32) return false;
    const uint8_t* xpr = file.data() + section->raw;
    auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, xpr + at, 4);
        return v;
    };
    if (std::memcmp(xpr, "XPR0", 4) != 0) return false;
    uint32_t header = u32(8), data = u32(16), format = u32(24);
    uint32_t code = (format >> 8) & 0xFF;
    uint32_t width = 1u << ((format >> 20) & 15), height = 1u << ((format >> 24) & 15);
    if (width > 1024 || height > 1024) return false;
    size_t at = size_t(header) + data;
    size_t pixels = size_t(width) * height;
    out.width = width;
    out.height = height;
    out.rgba.assign(pixels * 4, 0);
    auto put = [&](uint32_t x, uint32_t y, uint32_t argb) {
        uint8_t* p = out.rgba.data() + (size_t(y) * width + x) * 4;
        p[0] = uint8_t(argb >> 16);
        p[1] = uint8_t(argb >> 8);
        p[2] = uint8_t(argb);
        p[3] = uint8_t(argb >> 24);
    };
    auto have = [&](size_t bytes) { return at + bytes <= section->rsize; };
    if (code == 0x0C || code == 0x0E || code == 0x0F) {
        size_t block_bytes = code == 0x0C ? 8 : 16;
        if (!have(size_t(std::max(width / 4, 1u)) * std::max(height / 4, 1u) * block_bytes)) return false;
        for (uint32_t by = 0; by < height; by += 4)
            for (uint32_t bx = 0; bx < width; bx += 4) {
                const uint8_t* block = xpr + at;
                at += block_bytes;
                uint8_t alpha[16];
                const uint8_t* use_alpha = nullptr;
                if (code == 0x0E) {
                    for (int i = 0; i < 16; i++) alpha[i] = uint8_t(((block[i / 2] >> ((i & 1) * 4)) & 15) * 17);
                    use_alpha = alpha;
                } else if (code == 0x0F) {
                    Dxt5Alpha(block, alpha);
                    use_alpha = alpha;
                }
                uint32_t texels[16];
                PutBlockColors(code == 0x0C ? block : block + 8, code == 0x0C, texels, use_alpha);
                for (int i = 0; i < 16; i++) {
                    uint32_t x = bx + uint32_t(i % 4), y = by + uint32_t(i / 4);
                    uint32_t abgr = texels[i];
                    uint32_t argb = (abgr & 0xFF00FF00) | (abgr & 0xFF) << 16 | (abgr >> 16 & 0xFF);
                    if (x < width && y < height) put(x, y, argb);
                }
            }
        return true;
    }
    bool swizzled = code == 0x06 || code == 0x07;
    bool linear = code == 0x12 || code == 0x1E;
    if (!(swizzled || linear) || !have(pixels * 4)) return false;
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++) {
            size_t index = swizzled ? Swizzled(x, y, width, height) : size_t(y) * width + x;
            uint32_t argb;
            std::memcpy(&argb, xpr + at + index * 4, 4);
            if (code == 0x07 || code == 0x1E) argb |= 0xFF000000;
            put(x, y, argb);
        }
    return true;
}

}  // namespace app
