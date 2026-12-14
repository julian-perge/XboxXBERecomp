#pragma once
#include <cstddef>
#include <string>

namespace bridge {

struct Config {
    std::string game;
    std::string (*status_json)();
};

bool Start(const Config& config);
void AddLogLine(const char* text, size_t n);
void Stop();

std::string JsonString(const std::string& text);

}  // namespace bridge
