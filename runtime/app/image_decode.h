#pragma once
// The PNG decoder for the boot splash off Windows (app/splash.cpp). Windows decodes with WIC and has no use for it.
#if !defined(_WIN32)

#include <cstdint>
#include <filesystem>
#include <vector>

namespace app {

// Decodes the PNG at path to RGBA8 with alpha that is not premultiplied. For a file that it cannot read it logs the
// reason and returns false.
bool DecodePng(const std::filesystem::path& path, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

}  // namespace app

#endif  // !defined(_WIN32)
