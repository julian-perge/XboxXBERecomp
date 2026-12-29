#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bridge {

struct PadState {
    bool held;
    uint16_t buttons;
    uint8_t analog[8];
    int16_t lx, ly, rx, ry;
};

struct Config {
    std::string game;
    std::string (*status_json)();
    bool (*read_guest)(uint32_t address, uint32_t size, unsigned char* out);
    bool (*named_value)(const std::string& name, double* out);
    void (*set_pad)(const PadState& pad);
};

bool Start(const Config& config);
void AddLogLine(const char* text, size_t n);
void OnFrame();
bool FrameWanted();
void DeliverFrame(std::vector<unsigned char> bgra, uint32_t width, uint32_t height);
void Stop();

std::string JsonString(const std::string& text);

}  // namespace bridge
