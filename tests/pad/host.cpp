#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "app/app.h"
#include "app/platform.h"
#include "app/quit_prompt.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend_common.h"

static std::vector<std::string> speed_lines;

const app::GameInfo app::kGame{};
std::filesystem::path app::DataDir() { return std::filesystem::current_path(); }
void* app::Window() { return nullptr; }
bool app::platform::HasFocus() { return true; }
void logx::Write(Level, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char line[512];
    std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    std::puts(line);
    if (std::string_view(line).starts_with("speed:")) speed_lines.emplace_back(line);
}

namespace {

constexpr uint16_t kDpadLeft = 0x04, kDpadRight = 0x08, kLeftClick = 0x40, kRightClick = 0x80;
constexpr uint16_t kBothClicks = kLeftClick | kRightClick;
constexpr int kFrameMs = 16;

input::Pad Pressed(uint16_t buttons, bool a = false, bool b = false) {
    input::Pad pad;
    pad.connected = true;
    pad.buttons = buttons;
    pad.analog[0] = a ? 0xFF : 0;
    pad.analog[1] = b ? 0xFF : 0;
    return pad;
}

const input::Pad kNothing = Pressed(0), kA = Pressed(0, true), kB = Pressed(0, false, true);
const input::Pad kClicks = Pressed(kBothClicks);

input::Pad Tilted(int16_t lx) {
    input::Pad pad = kNothing;
    pad.lx = lx;
    return pad;
}

bool Quiet(const input::Pad& p) {
    bool analog = false;
    for (uint8_t v : p.analog) analog |= v != 0;
    return p.connected && !p.buttons && !analog && !p.lx && !p.ly && !p.rx && !p.ry;
}

// one player at one game, joined as the runtime joins them: the prompt steps each frame, then the game polls
struct Game {
    app::QuitPrompt prompt;
    input::FrontState front;
    input::QuietGate gate;
    uint64_t now = 5000;
    bool focused = true;
    bool quit = false;
    bool leaked = false;  // the game read a press
    input::Pad second = {};

    void Hold(const input::Pad& pad, int ms) {
        for (const uint64_t end = now + uint64_t(ms); now < end; now += kFrameMs) {
            const bool in_front = front.InFront(now, focused);
            quit |= prompt.Step(now, in_front, {pad, second, {}, {}});
            leaked |= !Quiet(gate.Pass(pad, prompt.Open() || !in_front));
        }
    }
    // the player goes to another window after a while in the game
    void Leave() {
        Hold(kNothing, 3100);
        focused = false;
    }
    void Tap(const input::Pad& pad) {
        Hold(pad, 100);
        Hold(kNothing, 100);
    }
    void Open() {
        Hold(kNothing, 100);
        Hold(kClicks, 1100);
        Hold(kNothing, 100);
        leaked = false;
    }
};

std::array<input::Pad, 4> ReadPads(int seq, const char* first, const char* second) {
    std::ofstream("first.txt") << "seq=" << seq << " buttons=" << first << '\n';
    std::ofstream("second.txt") << "seq=" << seq << " buttons=" << second << '\n';
    SDL_Delay(12);
#ifndef _WIN32
    input::Tick();
    SDL_PumpEvents();
#endif
    return input::Controllers();
}

bool SeparatePads() {
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x0000/0x0000");
    input::Init();
    const auto a = ReadPads(1, "a", "");
    const auto b = ReadPads(2, "", "b");
    return a[0].connected && a[1].connected && a[0].analog[0] && !a[1].analog[0] &&
           b[0].connected && b[1].connected && !b[0].analog[0] && !b[0].analog[1] && b[1].analog[1];
}

bool SpeedLines() {
    gpu::GameSpeed speed;
    gpu::PerfClock::time_point start{};
    speed.Step(1.0 / 60, start);
    for (int fps : {60, 144}) {
        for (int frame = 1; frame <= 5 * fps; frame++) {
            auto elapsed = std::chrono::seconds(1) * frame;
            speed.Step(1.0 / 60, start + gpu::PerfClock::duration(elapsed) / fps);
        }
        start += std::chrono::seconds(5);
    }
    return speed_lines == std::vector<std::string>{"speed: 1.000 game seconds per second at 60.0 fps",
                                                   "speed: 2.400 game seconds per second at 144.0 fps"};
}

struct Case {
    const char* name;
    std::function<bool(Game&)> passes;
};

const std::vector<Case> kCases = {
    {"five seconds of 1/60 s steps at 60 and 144 fps give speeds of 1.000 and 2.400", [](Game&) { return SpeedLines(); }},
    {"each virtual controller reads only its own presses", [](Game&) { return SeparatePads(); }},
    {"one stick click alone opens nothing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.Hold(Pressed(kLeftClick), 3000);
         g.Hold(kNothing, 100);
         g.Hold(Pressed(kRightClick), 3000);
         return !g.prompt.Open();
     }},
    {"both stick clicks for 0.9 s open nothing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         for (int i = 0; i < 3; i++) {
             g.Hold(kClicks, 900);
             g.Hold(kNothing, 100);
         }
         return !g.prompt.Open();
     }},
    {"one click each on two controllers opens nothing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.second = Pressed(kRightClick);
         g.Hold(Pressed(kLeftClick), 3000);
         return !g.prompt.Open();
     }},
    {"two controllers that hold both clicks one after the other for 1 s open nothing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.Hold(kClicks, 500);
         g.second = kClicks;
         g.Hold(kClicks, 100);
         g.Hold(kNothing, 700);
         return !g.prompt.Open();
     }},
    {"both stick clicks for 1 s open the prompt with Keep Playing selected",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.Hold(kClicks, 1000 + 2 * kFrameMs);
         return g.prompt.Open() && g.prompt.Selected() == app::QuitPrompt::Choice::KeepPlaying && !g.quit;
     }},
    {"the second controller opens the prompt too",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.second = kClicks;
         g.Hold(kNothing, 1100);
         return g.prompt.Open();
     }},
    {"both stick clicks held on keep the prompt closed after Keep Playing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.Hold(kClicks, 1100);
         g.Hold(Pressed(kBothClicks, false, true), 100);
         g.Hold(kClicks, 3000);
         return !g.prompt.Open() && !g.quit;
     }},
    {"A on Keep Playing closes the prompt, and the game goes on",
     [](Game& g) {
         g.Open();
         g.Tap(kA);
         return !g.prompt.Open() && !g.quit;
     }},
    {"B closes the prompt, also with Quit selected",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Tap(kB);
         return !g.prompt.Open() && !g.quit;
     }},
    {"D-pad right and A quit",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         if (g.quit || g.prompt.Selected() != app::QuitPrompt::Choice::Quit) return false;
         g.Tap(kA);
         return g.quit;
     }},
    {"left stick right and A quit",
     [](Game& g) {
         g.Open();
         g.Tap(Tilted(30000));
         g.Tap(kA);
         return g.quit;
     }},
    {"right, left and A keep playing, with the D-pad and with the stick",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Tap(Pressed(kDpadLeft));
         g.Tap(kA);
         g.Open();
         g.Tap(Tilted(30000));
         g.Tap(Tilted(-30000));
         g.Tap(kA);
         return !g.prompt.Open() && !g.quit;
     }},
    {"A that was held before the prompt opened chooses nothing",
     [](Game& g) {
         g.Hold(kNothing, 100);
         g.Hold(kA, 100);
         g.Hold(Pressed(kBothClicks, true), 1500);
         g.Hold(kA, 500);
         return g.prompt.Open() && !g.quit;
     }},
    {"the next prompt has Keep Playing selected again",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Tap(kB);
         g.Open();
         return g.prompt.Open() && g.prompt.Selected() == app::QuitPrompt::Choice::KeepPlaying;
     }},
    {"the prompt closes when the last controller is gone",
     [](Game& g) {
         g.Open();
         g.prompt.Step(g.now, true, {});
         return !g.prompt.Open();
     }},
    {"both stick clicks open nothing while the game is not in front",
     [](Game& g) {
         g.Leave();
         g.Hold(kClicks, 3000);
         g.focused = true;
         g.Hold(kClicks, 3000);
         return !g.prompt.Open();
     }},
    {"a press while the game is not in front answers no prompt",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Leave();
         g.Tap(kA);
         g.Hold(kA, 100);
         g.focused = true;
         g.Hold(kA, 100);
         return g.prompt.Open() && !g.quit;
     }},
    {"what is held when a minimized game comes back answers no prompt",
     [](Game& g) {
         g.Open();
         g.Leave();
         g.Hold(kNothing, kFrameMs);  // the last frame before the window draws no more
         g.focused = true;
         g.Hold(kB, 100);
         return g.prompt.Open();
     }},
    {"the game reads every press while it is in front",
     [](Game& g) {
         g.Hold(kNothing, 100);
         if (g.leaked) return false;
         g.Hold(kA, 100);
         return g.leaked;
     }},
    {"a game that never had the focus reads every press",
     [](Game& g) {
         g.focused = false;
         g.Hold(kNothing, 100);
         if (g.leaked) return false;
         g.Hold(kA, 100);
         return g.leaked;
     }},
    {"in a game that never had the focus the prompt opens and quits",
     [](Game& g) {
         g.focused = false;
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Tap(kA);
         return g.quit && !g.leaked;
     }},
    {"a game that got the focus late and lost it reads nothing",
     [](Game& g) {
         g.focused = false;
         g.Tap(kA);
         g.focused = true;
         g.leaked = false;
         g.Leave();
         g.Tap(kA);
         return !g.leaked;
     }},
    {"a game that lost the focus right after its start reads every press",
     [](Game& g) {
         g.Hold(kNothing, 500);
         g.focused = false;
         g.Hold(kNothing, 5000);
         if (g.leaked) return false;
         g.Hold(kA, 100);
         return g.leaked;
     }},
    {"the game reads nothing while the prompt is open, nor the A that closed it",
     [](Game& g) {
         g.Open();
         g.Tap(Pressed(kDpadRight));
         g.Tap(Tilted(-30000));
         g.Hold(kA, 2000);
         if (g.leaked || g.prompt.Open()) return false;
         g.Hold(kNothing, 100);
         g.Hold(kA, 100);
         return g.leaked;
     }},
    {"the game reads nothing while it is not in front, nor what is held when it comes back",
     [](Game& g) {
         g.Leave();
         input::Pad all = Pressed(0xFF, true, true);
         for (uint8_t& v : all.analog) v = 0xFF;
         all.lx = all.ry = 32767;
         all.ly = all.rx = -32768;
         for (int i = 0; i < 5; i++) g.Tap(all);
         g.Hold(all, 100);
         g.focused = true;
         g.Hold(all, 2000);
         return !g.leaked;
     }},
    {"a control that is held when the game comes back does not hold back another one",
     [](Game& g) {
         g.Leave();
         g.Hold(kA, 100);
         g.focused = true;
         g.Hold(kA, 100);
         const input::Pad read = g.gate.Pass(Pressed(kDpadLeft, true), false);
         return !g.leaked && read.buttons == kDpadLeft && !read.analog[0];
     }},
    {"two equal states with another padding byte are no change",
     [](Game&) {
         input::Pad a = kA, b = kA;
         std::memset(reinterpret_cast<char*>(&a) + 1, 0x00, 1);
         std::memset(reinterpret_cast<char*>(&b) + 1, 0xFF, 1);
         const bool bytes_differ = std::memcmp(&a, &b, sizeof(a)) != 0;
         return bytes_differ && a == b && a != kB;
     }},
    {"a stick that rests beside its middle plays again at once",
     [](Game& g) {
         g.Leave();
         g.Hold(Tilted(3000), 100);
         return g.gate.Pass(Tilted(3000), false).lx == 3000 && g.gate.Pass(Tilted(30000), false).lx == 30000;
     }},
};

}  // namespace

int main() {
    int failed = 0;
    for (const Case& c : kCases) {
        Game game;
        const bool passed = c.passes(game);
        std::printf("%s %s\n", passed ? "ok  " : "FAIL", c.name);
        failed += !passed;
    }
    if (failed) std::printf("FAIL: %d of %zu checks\n", failed, kCases.size());
    else std::printf("PASS: %zu checks\n", kCases.size());
    return failed ? 1 : 0;
}
