#pragma once
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>

union SDL_Event;

namespace input {

// the console controller's report, analog buttons are 0-255
struct Pad {
    bool connected = false;
    uint16_t buttons = 0;  // dpad up/down/left/right, start, back, left thumb, right thumb
    uint8_t analog[8] = {};  // A B X Y black white left trigger right trigger
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;

    // not memcmp: the byte after connected is padding, which holds any value
    bool operator==(const Pad&) const = default;
};

// RecompLauncher can start a game behind another window, and a player with only a controller cannot bring it to the
// front. So a game counts as in front until it kept the focus for a while: the launcher's window can also take it from a
// game that has just opened.
class FrontState {
public:
    bool InFront(uint64_t now_ms, bool focused) {
        constexpr uint64_t kKeptMs = 3000;
        if (kept_) return focused;
        if (!focused) since_.reset();
        else if (!since_) since_ = now_ms;
        kept_ = since_ && now_ms - *since_ >= kKeptMs;
        return true;
    }

private:
    bool kept_ = false;
    std::optional<uint64_t> since_;
};

// What a controller held while the game read nothing counts again only after a release.
class QuietGate {
public:
    Pad Pass(Pad pad, bool quiet) {
        constexpr int kStickAtRest = 8000, kAnalogAtRest = 30;  // about the dead zones of XINPUT
        auto tilted = [](int x, int y) { return std::abs(x) > kStickAtRest || std::abs(y) > kStickAtRest; };
        uint32_t held = pad.buttons;
        for (int i = 0; i < 8; i++) held |= uint32_t(pad.analog[i] > kAnalogAtRest) << (16 + i);
        held |= uint32_t(tilted(pad.lx, pad.ly)) << 24 | uint32_t(tilted(pad.rx, pad.ry)) << 25;
        blocked_ = quiet ? ~0u : blocked_ & held;
        pad.buttons &= uint16_t(~blocked_);
        for (int i = 0; i < 8; i++)
            if (blocked_ >> (16 + i) & 1) pad.analog[i] = 0;
        if (blocked_ >> 24 & 1) pad.lx = pad.ly = 0;
        if (blocked_ >> 25 & 1) pad.rx = pad.ry = 0;
        return pad;
    }

private:
    uint32_t blocked_ = 0;
};

void Init();  // window thread, before boot; the game code window starts it earlier
// window thread, each event of its loop: SDL's events are pumped there alone, so the plug and unplug notices come from it
void OnEvent(const SDL_Event& e);
#ifndef _WIN32
// window thread, each turn of its loop: the next state of the XBE_VIRTUAL_PAD test controller
void Tick();
#endif
uint16_t HeldOnAnyController();  // face buttons as XINPUT_GAMEPAD_A/B/X/Y masks, GameInfo::pad left out
// the controller on that port, then GameInfo::pad; nothing pressed while a game that RecompLauncher started is muted or
// not InFront
Pad Poll(int port);
bool StartedByLauncher();
bool InFront();  // FrontState of the game window
std::array<Pad, 4> Controllers();  // as they are, without GameInfo::pad
void SetMuted(bool muted);
void SetBridgePad(const Pad& pad);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace input
