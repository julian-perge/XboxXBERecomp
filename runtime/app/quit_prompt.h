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
        enum : uint32_t { kClicks = 1, kLeft = 2, kRight = 4, kA = 8, kB = 16, kAll = 31 };
        bool connected = false;
        uint32_t held = 0;
        for (const input::Pad& p : pads) {
            connected |= p.connected;
            if ((p.buttons & 0xC0) == 0xC0) held |= kClicks;
            if (p.buttons & 0x04 || p.lx < -kStickTilted) held |= kLeft;
            if (p.buttons & 0x08 || p.lx > kStickTilted) held |= kRight;
            if (p.analog[0]) held |= kA;
            if (p.analog[1]) held |= kB;
        }
        const uint32_t pressed = in_front ? held & ~held_ : 0;
        held_ = in_front ? held : kAll;

        if (!open_) {
            if (pressed & kClicks) clicks_since_ = now_ms;
            if (!in_front || !(held & kClicks)) clicks_since_.reset();
            if (clicks_since_ && now_ms - *clicks_since_ >= kHoldMs) {
                open_ = true;
                choice_ = Choice::KeepPlaying;
                clicks_since_.reset();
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
    std::optional<uint64_t> clicks_since_;
};

// each frame inside the ImGui frame, after GameInfo::ui; without RecompLauncher it does nothing
void DrawQuitPrompt();

}  // namespace app
