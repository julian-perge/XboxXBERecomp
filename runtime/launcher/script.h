#pragma once
#include <SDL3/SDL.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace launcher {

struct ScriptHost {
    std::function<std::string(const std::string& what)> query;
    std::function<bool(const std::string& id, float& x, float& y)> center;
    std::function<void(const std::filesystem::path& file)> shot;
    std::function<void(const std::string& path)> disc;
    std::function<void()> quit;
};

class Script {
public:
    bool Load(const std::filesystem::path& file);
    void Attach();
    void Tick(SDL_Window* window, ScriptHost& host);
    bool Running() const { return at_ < lines_.size(); }
    int Failures() const { return failures_; }

private:
    void Press(int button, bool down);
    std::vector<std::string> lines_;
    size_t at_ = 0;
    uint64_t wait_until_ = 0;
    int pad_release_ = -1;
    uint64_t release_at_ = 0;
    int failures_ = 0;
    std::filesystem::path shots_;
    SDL_Joystick* pad_ = nullptr;
};

}  // namespace launcher
