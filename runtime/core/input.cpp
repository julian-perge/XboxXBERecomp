// controllers through SDL: Xbox, PlayStation and Switch pads read into the console controller's report
#include "core/input.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <SDL3/SDL.h>

#include "app/app.h"
#include "app/platform.h"
#include "core/diag.h"
#include "core/log.h"

namespace input {

namespace {

// a controller takes the lowest free port when it is plugged in and keeps it until it is unplugged
std::mutex g_lock;
bool g_sdl = false;
SDL_Gamepad* g_pads[4] = {};
Pad g_bridge;
bool g_muted = false;
QuietGate g_gates[4];
FrontState g_front;

void AddPad(SDL_JoystickID id) {
    for (SDL_Gamepad* pad : g_pads)
        if (pad && SDL_GetGamepadID(pad) == id) return;
    SDL_Gamepad** slot = std::find(std::begin(g_pads), std::end(g_pads), nullptr);
    if (slot == std::end(g_pads)) return;
    *slot = SDL_OpenGamepad(id);
    const char* name = *slot ? SDL_GetGamepadName(*slot) : SDL_GetError();
#ifdef _WIN32
    const auto level = SDL_IsJoystickVirtual(id) ? logx::Level::Report : logx::Level::Info;
#else
    const auto level = logx::Level::Report;
#endif
    logx::Write(level, "input: controller %d %s: %s", int(slot - g_pads) + 1, *slot ? "plugged in" : "failed to open",
                name ? name : "");
}

void RemovePad(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++) {
        if (!g_pads[i] || SDL_GetGamepadID(g_pads[i]) != id) continue;
        SDL_CloseGamepad(g_pads[i]);
        g_pads[i] = nullptr;
        LOGI("input: controller %d unplugged", i + 1);
    }
}

// XBE_VIRTUAL_PAD and XBE_VIRTUAL_PAD2 each name a file relative to the data folder, by default the executable's folder.
// SDL attaches a virtual gamepad for each file. It reaches Poll through the same SDL_Gamepad calls as a real one.
// Each new seq in the file sets its state:
//   seq=<n> buttons=<SDL button names, comma separated> lx=<n> ly=<n> rx=<n> ry=<n> lt=<n> rt=<n>
// Sticks are -32768 to 32767 with y down and triggers are 0 to 32767, as SDL_GetGamepadAxis reports them.
struct VirtualPad {
    std::filesystem::path file;
    SDL_Joystick* joy = nullptr;
    long seq = -1;
    uint64_t last_read = 0;
} g_virtual[2];

void AttachVirtualPad(VirtualPad& pad, const char* variable) {
    const char* v = std::getenv(variable);
    if (!v || !v[0]) return;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;  // These are the standard buttons in SDL_GamepadButton order.
    desc.name = "XBE virtual pad";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    pad.joy = id ? SDL_OpenJoystick(id) : nullptr;
    if (!pad.joy) {
        LOGE("input: %s is set but SDL attached no virtual gamepad: %s", variable, SDL_GetError());
        return;
    }
    pad.file = app::DataDir() / v;
    LOGR("input: virtual pad attached, states come from %s", pad.file.string().c_str());
}

void ApplyVirtualPad(SDL_Joystick* joy, const std::string& line) {
    bool down[SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1] = {};
    int axes[SDL_GAMEPAD_AXIS_COUNT] = {};
    for (size_t at = 0; at < line.size();) {
        size_t end = line.find(' ', at);
        if (end == std::string::npos) end = line.size();
        std::string token = line.substr(at, end - at);
        at = end + 1;
        size_t eq = token.find('=');
        if (eq == std::string::npos) continue;
        std::string key = token.substr(0, eq), value = token.substr(eq + 1);
        if (key == "buttons") {
            for (size_t b = 0; b < value.size();) {
                size_t comma = value.find(',', b);
                if (comma == std::string::npos) comma = value.size();
                SDL_GamepadButton button = SDL_GetGamepadButtonFromString(value.substr(b, comma - b).c_str());
                if (button >= 0 && button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) down[button] = true;
                b = comma + 1;
            }
            continue;
        }
        constexpr const char* kAxes[] = {"lx", "ly", "rx", "ry", "lt", "rt"};
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++)
            if (key == kAxes[a]) axes[a] = std::clamp(std::atoi(value.c_str()), -32768, 32767);
    }
    for (int b = 0; b <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT; b++) SDL_SetJoystickVirtualButton(joy, b, down[b]);
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++) {
        // SDL reads a virtual trigger axis over its whole range: -32768 is released and 32767 is fully pressed
        int raw = a >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? axes[a] * 2 - 32768 : axes[a];
        SDL_SetJoystickVirtualAxis(joy, a, Sint16(std::clamp(raw, -32768, 32767)));
    }
}

void TickVirtualPad(VirtualPad& pad) {
    if (!pad.joy) return;
    uint64_t now = SDL_GetTicks();
    if (now - pad.last_read < 10) return;
    pad.last_read = now;
    std::ifstream file(pad.file);
    std::string line;
    // A line without its line end is a file that the writer has not finished.
    if (!std::getline(file, line) || file.eof()) return;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.rfind("seq=", 0) != 0) return;
    long seq = std::atol(line.c_str() + 4);
    if (seq == pad.seq) return;
    pad.seq = seq;
    ApplyVirtualPad(pad.joy, line);
    LOGR("input: virtual pad %s", line.c_str());
}

// once a millisecond at most, however many ports and threads read
void UpdatePads() {
#ifdef _WIN32
    static uint64_t last = 0;
    uint64_t now = SDL_GetTicks();
    if (!g_sdl || now == last) return;
    last = now;
    for (VirtualPad& pad : g_virtual) TickVirtualPad(pad);
    SDL_PumpEvents();
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) RemovePad(e.gdevice.which);
    }
#endif
}

Pad Read(int port) {
    Pad p;
    if (SDL_Gamepad* pad = port >= 0 && port < 4 ? g_pads[port] : nullptr) {
        p.connected = true;
        constexpr SDL_GamepadButton kButtons[] = {
            SDL_GAMEPAD_BUTTON_DPAD_UP,   SDL_GAMEPAD_BUTTON_DPAD_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_LEFT,
            SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,
            SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
        for (int i = 0; i < 8; i++) p.buttons |= uint16_t(SDL_GetGamepadButton(pad, kButtons[i]) << i);
        // A B X Y black white
        constexpr SDL_GamepadButton kAnalog[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
                                                 SDL_GAMEPAD_BUTTON_WEST,  SDL_GAMEPAD_BUTTON_NORTH,
                                                 SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
        for (int i = 0; i < 6; i++) p.analog[i] = SDL_GetGamepadButton(pad, kAnalog[i]) ? 0xFF : 0;
        auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(pad, a)); };
        // 0 to 32767 into 0 to 255
        p.analog[6] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0) >> 7);
        p.analog[7] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0) >> 7);
        // SDL's sticks have y down
        // not plain negation: -32768 has no positive
        p.lx = int16_t(axis(SDL_GAMEPAD_AXIS_LEFTX));
        p.ly = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_LEFTY));
        p.rx = int16_t(axis(SDL_GAMEPAD_AXIS_RIGHTX));
        p.ry = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_RIGHTY));
    }
    return p;
}

bool Front() {
#ifdef _WIN32
    const bool focused = GetForegroundWindow() == app::Window();
#else
    const bool focused = app::platform::HasFocus();
#endif
    return g_front.InFront(SDL_GetTicks(), focused);
}

}  // namespace

void OnEvent(const SDL_Event& e) {
    if (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED) return;
    std::lock_guard lock(g_lock);
    if (!g_sdl) return;
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
    else RemovePad(e.gdevice.which);
}

#ifndef _WIN32
void Tick() {
    for (VirtualPad& pad : g_virtual) TickVirtualPad(pad);
}
#endif

void Init() {
    if (g_sdl) return;  // started already for the game code window
    // WGI reads the triggers apart and HIDAPI takes PlayStation and Switch pads. Reads come from the guest's threads,
    // so SDL's own thread takes the device notices.
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        LOGE("input: SDL failed to start, no controllers: %s", SDL_GetError());
        return;
    }
    int v = SDL_GetVersion();
    LOGI("input: SDL %d.%d.%d", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
    AttachVirtualPad(g_virtual[0], "XBE_VIRTUAL_PAD");
    AttachVirtualPad(g_virtual[1], "XBE_VIRTUAL_PAD2");
    std::lock_guard lock(g_lock);
    g_sdl = true;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; i++) AddPad(ids[i]);
        SDL_free(ids);
    }
}

Pad Poll(int port) {
    Pad p;
    bool quiet = false;
    {
        std::lock_guard lock(g_lock);
        UpdatePads();
        p = Read(port);
        quiet = StartedByLauncher() && (g_muted || !Front());
    }
    if (app::kGame.pad) app::kGame.pad(port, p);
    if (port == 0 && diag::Bridge()) {
        std::lock_guard lock(g_lock);
        p.connected = true;
        p.buttons |= g_bridge.buttons;
        for (int i = 0; i < 8; i++) p.analog[i] = std::max(p.analog[i], g_bridge.analog[i]);
        if (g_bridge.lx) p.lx = g_bridge.lx;
        if (g_bridge.ly) p.ly = g_bridge.ly;
        if (g_bridge.rx) p.rx = g_bridge.rx;
        if (g_bridge.ry) p.ry = g_bridge.ry;
    }
    if (!StartedByLauncher()) return p;
    std::lock_guard lock(g_lock);
    return g_gates[port].Pass(p, quiet);
}

bool StartedByLauncher() {
    static const bool on = [] {
        const char* v = std::getenv("RECOMPLAUNCHER");
        return v && *v && *v != '0';
    }();
    return on;
}

bool InFront() {
    std::lock_guard lock(g_lock);
    return Front();
}

std::array<Pad, 4> Controllers() {
    std::lock_guard lock(g_lock);
    UpdatePads();
    return {Read(0), Read(1), Read(2), Read(3)};
}

void SetMuted(bool muted) {
    std::lock_guard lock(g_lock);
    g_muted = muted;
    // also for a port that the game does not poll while it is muted
    if (muted)
        for (QuietGate& gate : g_gates) gate.Pass({}, true);
}

void SetBridgePad(const Pad& pad) {
    std::lock_guard lock(g_lock);
    g_bridge = pad;
}

uint16_t HeldOnAnyController() {
    constexpr std::pair<SDL_GamepadButton, uint16_t> kFaceButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000}, {SDL_GAMEPAD_BUTTON_EAST, 0x2000},
        {SDL_GAMEPAD_BUTTON_WEST, 0x4000},  {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};
    std::lock_guard lock(g_lock);
    UpdatePads();
    uint16_t held = 0;
    for (SDL_Gamepad* pad : g_pads)
        for (auto [button, mask] : kFaceButtons)
            if (pad && SDL_GetGamepadButton(pad, button)) held |= mask;
    return held;
}

// the motors run until set again
void Rumble(int port, uint16_t left, uint16_t right) {
    if (app::kGame.rumble) app::kGame.rumble(port, left, right);
    std::lock_guard lock(g_lock);
    if (port >= 0 && port < 4 && g_pads[port]) SDL_RumbleGamepad(g_pads[port], left, right, 0);
}

}  // namespace input
