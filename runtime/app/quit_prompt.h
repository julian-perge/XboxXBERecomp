#pragma once
#include <array>
#include <cstdint>
#include <optional>

#include "core/input.h"

namespace app {

// Both stick clicks of one controller, held for a second, open it. Every step counts a button only when it goes down
// while the game is in front, so one that was held before does nothing.
class QuitPrompt {
public:
    enum class Choice { KeepPlaying, Quit };

    // each frame; true when the player chose Quit
    bool Step(uint64_t now_ms, bool in_front, const std::array<input::Pad, 4>& pads) {
        constexpr uint64_t kHoldMs = 1000;
        constexpr int kStickTilted = 16000;
        enum : uint32_t { kLeft = 1, kRight = 2, kA = 4, kB = 8, kClicks = 16, kAll = 255 };  // kClicks << controller
        bool connected = false;
        uint32_t held = 0;
        for (int i = 0; i < 4; i++) {
            const input::Pad& p = pads[i];
            connected |= p.connected;
            if ((p.buttons & 0xC0) == 0xC0) held |= kClicks << i;
            if (p.buttons & 0x04 || p.lx < -kStickTilted) held |= kLeft;
            if (p.buttons & 0x08 || p.lx > kStickTilted) held |= kRight;
            if (p.analog[0]) held |= kA;
            if (p.analog[1]) held |= kB;
        }
        const uint32_t pressed = in_front ? held & ~held_ : 0;
        held_ = in_front ? held : kAll;

        if (!open_) {
            for (int i = 0; i < 4; i++) {
                std::optional<uint64_t>& since = clicks_since_[i];
                if (pressed & kClicks << i) since = now_ms;
                if (!in_front || !(held & kClicks << i)) since.reset();
                open_ |= since && now_ms - *since >= kHoldMs;
            }
            if (open_) {
                choice_ = Choice::KeepPlaying;
                clicks_since_ = {};
            }
            return false;
        }
        if (!connected || pressed & kB) {  // without a controller nobody could answer
            open_ = false;
        } else if (pressed & kA) {
            if (choice_ == Choice::Quit) return true;
            open_ = false;
        } else if (pressed & kLeft) {
            choice_ = Choice::KeepPlaying;
        } else if (pressed & kRight) {
            choice_ = Choice::Quit;
        }
        return false;
    }
    bool Open() const { return open_; }
    Choice Selected() const { return choice_; }

private:
    bool open_ = false;
    Choice choice_ = Choice::KeepPlaying;
    uint32_t held_ = ~0u;
    std::array<std::optional<uint64_t>, 4> clicks_since_;  // by controller
};

// each frame inside the ImGui frame, after GameInfo::ui; without RecompLauncher it does nothing
void DrawQuitPrompt();

}  // namespace app
