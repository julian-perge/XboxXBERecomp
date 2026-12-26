#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "kernel/crypto.h"

namespace app {

inline std::string RecompilerKey(const std::filesystem::path& compiler) {
    namespace fs = std::filesystem;
#ifdef _WIN32
    std::vector<fs::path> inputs{"xbe_recomp.exe"};
#else
    std::vector<fs::path> inputs{"xbe_recomp"};
#endif
    std::error_code ec;
    for (const char* dir : {"config", "xdk"}) {
        fs::recursive_directory_iterator it(compiler / dir, ec);
        while (!ec && it != fs::recursive_directory_iterator{}) {
            if (it->is_regular_file(ec) && it->path().filename() != ".DS_Store")
                inputs.push_back(it->path().lexically_relative(compiler));
            if (ec) return {};
            it.increment(ec);
        }
        if (ec) return {};
    }
    std::sort(inputs.begin(), inputs.end());
    alignas(8) uint8_t ctx[128];
    crypto::ShaInit(ctx);
    uint8_t buffer[65536];
    for (const fs::path& input : inputs) {
        auto size = fs::file_size(compiler / input, ec);
        if (ec) return {};
        auto name = input.generic_u8string();
        crypto::ShaUpdate(ctx, reinterpret_cast<const uint8_t*>(name.c_str()), name.size() + 1);
        std::string length = std::to_string(size);
        crypto::ShaUpdate(ctx, reinterpret_cast<const uint8_t*>(length.c_str()), length.size() + 1);
        std::ifstream file(compiler / input, std::ios::binary);
        if (!file) return {};
        while (size) {
            size_t count = std::min<uintmax_t>(size, sizeof(buffer));
            if (!file.read(reinterpret_cast<char*>(buffer), count)) return {};
            crypto::ShaUpdate(ctx, buffer, count);
            size -= count;
        }
    }
    uint8_t digest[20];
    crypto::ShaFinal(ctx, digest);
    std::string hex;
    for (uint8_t b : digest) {
        hex += "0123456789abcdef"[b >> 4];
        hex += "0123456789abcdef"[b & 15];
    }
    return hex;
}

inline bool WriteStamp(const std::filesystem::path& stamp, const std::string& text) {
    std::filesystem::path temp = stamp;
    temp += ".tmp";
    std::ofstream out(temp);
    out << text << "\n";
    out.close();
    if (!out) return false;
    std::error_code ec;
    std::filesystem::rename(temp, stamp, ec);
    return !ec;
}

}
