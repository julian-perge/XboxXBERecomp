#include "launcher/script.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "app/app.h"
#include "core/log.h"

namespace launcher {

namespace {

constexpr uint64_t kSettleMs = 120;

void PushKey(SDL_Keycode key, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.key = key;
    e.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    e.key.down = down;
    e.key.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&e);
}

void PushMouse(SDL_Window* window, float x, float y) {
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = SDL_GetWindowID(window);
    e.motion.x = x * float(w) / 1280.0f;
    e.motion.y = y * float(h) / 720.0f;
    e.motion.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&e);
}

void PushButton(SDL_Window* window, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.windowID = SDL_GetWindowID(window);
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = down;
    e.button.clicks = 1;
    e.button.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&e);
}

}  // namespace

bool Script::Load(const std::filesystem::path& file) {
    std::ifstream f(file);
    if (!f) return false;
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty() && line[0] != '#') lines_.push_back(line);
    }
    const char* dir = std::getenv("XBE_LAUNCHER_SHOTS");
    shots_ = dir && dir[0] ? std::filesystem::path(dir) : file.parent_path();
    LOGR("launcher-script: %zu commands from %s", lines_.size(), app::Utf8Path(file).c_str());
    return true;
}

void Script::Attach() {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
    desc.name = "Launcher script pad";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    pad_ = id ? SDL_OpenJoystick(id) : nullptr;
    LOGR("launcher-script: virtual pad %s", pad_ ? "attached" : SDL_GetError());
}

void Script::Press(int button, bool down) {
    if (!pad_) return;
    SDL_SetJoystickVirtualButton(pad_, button, down);
}

void Script::Tick(SDL_Window* window, ScriptHost& host) {
    uint64_t now = SDL_GetTicks();
    if (pad_release_ >= 0 && now >= release_at_) {
        Press(pad_release_, false);
        pad_release_ = -1;
    }
    if (now < wait_until_ || pad_release_ >= 0 || !Running()) return;
    std::string line = lines_[at_++];
    std::istringstream in(line);
    std::string op;
    in >> op;
    std::string rest;
    std::getline(in >> std::ws, rest);
    LOGR("launcher-script: %s", line.c_str());
    wait_until_ = now + kSettleMs;
    if (op == "key") {
        SDL_Keycode key = SDL_GetKeyFromName(rest.c_str());
        if (key == SDLK_UNKNOWN) {
            failures_++;
            LOGR("launcher-script: FAIL no key named %s", rest.c_str());
            return;
        }
        PushKey(key, true);
        PushKey(key, false);
    } else if (op == "pad") {
        SDL_GamepadButton button = SDL_GetGamepadButtonFromString(rest.c_str());
        if (button == SDL_GAMEPAD_BUTTON_INVALID || !pad_) {
            failures_++;
            LOGR("launcher-script: FAIL no pad button %s", rest.c_str());
            return;
        }
        Press(button, true);
        pad_release_ = button;
        release_at_ = now + 60;
        wait_until_ = now + 60 + kSettleMs;
    } else if (op == "mouse" || op == "click") {
        float x = 0, y = 0;
        if (!rest.empty() && rest[0] == '#') {
            if (!host.center(rest.substr(1), x, y)) {
                failures_++;
                LOGR("launcher-script: FAIL no element %s", rest.c_str());
                return;
            }
        } else {
            std::istringstream(rest) >> x >> y;
        }
        PushMouse(window, x, y);
        if (op == "click") {
            PushButton(window, true);
            PushButton(window, false);
        }
    } else if (op == "wheel") {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.windowID = SDL_GetWindowID(window);
        e.wheel.y = -std::strtof(rest.c_str(), nullptr);
        SDL_PushEvent(&e);
    } else if (op == "wait") {
        wait_until_ = now + std::strtoull(rest.c_str(), nullptr, 10);
    } else if (op == "shot") {
        std::error_code ec;
        std::filesystem::create_directories(shots_, ec);
        host.shot(shots_ / (rest + ".png"));
    } else if (op == "expect") {
        size_t space = rest.find(' ');
        std::string what = rest.substr(0, space);
        std::string want = space == std::string::npos ? std::string() : rest.substr(space + 1);
        std::string got = host.query(what);
        bool ok = got == want;
        if (!ok) failures_++;
        LOGR("launcher-script: %s %s is \"%s\"%s", ok ? "PASS" : "FAIL", what.c_str(), got.c_str(),
             ok ? "" : (", expected \"" + want + "\"").c_str());
    } else if (op == "disc") {
        host.disc(rest);
    } else if (op == "log") {
        LOGR("launcher-script: note %s", rest.c_str());
    } else if (op == "quit") {
        LOGR("launcher-script: done, %d failures", failures_);
        host.quit();
    } else {
        failures_++;
        LOGR("launcher-script: FAIL unknown command %s", op.c_str());
    }
    if (!Running() && op != "quit") LOGR("launcher-script: done, %d failures", failures_);
}

}  // namespace launcher
