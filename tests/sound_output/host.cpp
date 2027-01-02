#include "audio/audio.h"
#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

void logx::Write(Level, const char*, ...) {}

#ifdef TEST_SDL_OUTPUT
bool OpenedDummy();
bool OpenedDevice();
bool InDeviceCallback();
#endif

namespace {

using namespace std::chrono_literals;

void Require(bool condition, const char* description) {
    if (condition) return;
    std::fprintf(stderr, "FAIL %s\n", description);
    std::exit(1);
}

bool Advances(const std::atomic<uint32_t>& frames) {
    auto before = frames.load();
    auto until = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < until) {
        if (frames.load() > before) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

}

int main(int argc, char**) {
    const bool expect_fallback = argc == 2;
    static std::atomic<uint32_t> frames{0};
#ifdef TEST_SDL_OUTPUT
    static std::atomic<uint32_t> callback_frames{0};
#endif
    audio::SetPaused(true);
    audio::StartOutput([](float* out, uint32_t count) {
        Require(count != 0, "output requested an empty block");
#ifdef _WIN32
        Require(audio::g_queue_ms < 100, "render exceeded the Windows queue ceiling");
#endif
        std::fill_n(out, count * audio::kChannels, 0.0f);
#ifdef TEST_SDL_OUTPUT
        if (InDeviceCallback()) callback_frames += count;
#endif
        frames += count;
    });
    std::this_thread::sleep_for(200ms);
    Require(frames == 0, "output rendered while starting paused");
    audio::SetPaused(false);
    Require(Advances(frames), "output did not render after initial resume");
    audio::SetPaused(true);
    std::this_thread::sleep_for(200ms);
    auto stopped = frames.load();
    auto shortfalls = audio::g_starved.load();
    std::this_thread::sleep_for(200ms);
    Require(frames == stopped, "output rendered during pause");
    Require(audio::g_starved == shortfalls, "paused output reported shortfalls");
    audio::SetPaused(false);
    Require(Advances(frames), "output did not render after a second resume");
#ifdef TEST_SDL_OUTPUT
    Require(OpenedDummy() != expect_fallback, "SDL opened an unexpected device");
    Require(OpenedDevice() != expect_fallback, "SDL selected an unexpected device path");
    Require((callback_frames != 0) != expect_fallback, "SDL rendered on an unexpected path");
#else
    Require(!expect_fallback, "fallback selection requires the SDL fixture");
#endif
    std::puts("sound output pause and resume passed");
}
