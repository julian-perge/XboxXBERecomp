// The mixer's output goes through SDL audio on the hosts that have no XAudio2.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <thread>

#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {

// the console's stereo downmix in the DOLBY image, as in xaudio2.cpp: centre and back pair at -3 dB, no sub
constexpr float kCentreFold = 0.707f;
constexpr float kBackFold = 0.707f;

constexpr uint32_t kFrames = kRate / 100;
constexpr uint32_t kOutputs = 2;
constexpr int kBlockBytes = int(kFrames * kOutputs * sizeof(float));
// A device may ask for more than one block at a time, a 2048 frame period is 42.7 ms. The limit only stops a runaway
// request.
constexpr int kMaxBlocks = 20;
// One second of blocks passes between two tries to open a device.
constexpr uint32_t kRetryBlocks = 100;

std::atomic<uint32_t> g_mode{kOutputAuto};
std::atomic<bool> g_paused{false};

struct Output {
    std::function<void(float*, uint32_t)> render;
    SDL_AudioStream* stream = nullptr;
    std::atomic<uint64_t> last_pull_ns{0};
    bool muted = false;
    bool open_failed = false;
    bool paused = false;
    float mix[kFrames * kChannels];
    float out[kFrames * kOutputs];
};

// L = FL + kCentreFold C + kBackFold BL and R = FR + kCentreFold C + kBackFold BR without the sub. Mono hears the
// average of the two, as the console's mono downmix.
void FoldToStereo(const float* mix, float* out, bool mono) {
    for (uint32_t i = 0; i < kFrames; i++, mix += kChannels, out += kOutputs) {
        float left = mix[0] + kCentreFold * mix[2] + kBackFold * mix[4];
        float right = mix[1] + kCentreFold * mix[2] + kBackFold * mix[5];
        if (mono) left = right = (left + right) * 0.5f;
        out[0] = left;
        out[1] = right;
    }
}

void SDLCALL Pull(void* userdata, SDL_AudioStream* stream, int additional, int total) {
    auto* o = static_cast<Output*>(userdata);
    o->last_pull_ns = SDL_GetTicksNS();
    int blocks = std::min((additional + kBlockBytes - 1) / kBlockBytes, kMaxBlocks);
    int queued = std::max(0, total - additional);
    for (int b = 0; b < blocks; b++) {
        if (g_paused) return;
        g_queue_ms = uint64_t(queued) * 1000 / (kRate * kOutputs * sizeof(float));
        o->render(o->mix, kFrames);
        FoldToStereo(o->mix, o->out, IsMono());
        if (!SDL_PutAudioStreamData(stream, o->out, kBlockBytes)) {
            ++g_starved;
            return;
        }
        queued += kBlockBytes;
    }
    if (queued < total && !g_paused) ++g_starved;
}

bool Open(Output* o) {
    SDL_AudioSpec spec{SDL_AUDIO_F32, int(kOutputs), int(kRate)};
    // SDL moves a stream on the default device to the new default device by itself
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, Pull, o);
    // XBE_MUTE keeps the mixer running at its rate, so a test run has the timing of a run with sound
    if (stream && o->muted) SDL_SetAudioStreamGain(stream, 0.0f);
    o->last_pull_ns = SDL_GetTicksNS();
    o->paused = g_paused;
    if (!stream || (!o->paused && !SDL_ResumeAudioStreamDevice(stream))) {
        if (!o->open_failed) LOGE("audio: SDL opened no output device, no sound: %s", SDL_GetError());
        o->open_failed = true;
        if (stream) SDL_DestroyAudioStream(stream);
        return false;
    }
    o->open_failed = false;
    o->stream = stream;
    LOGR("audio: %s output, %u device channels%s", IsMono() ? "mono" : "stereo", kOutputs, o->muted ? ", XBE_MUTE" : "");
    return true;
}

void Close(Output* o) {
    // SDL waits for a running callback to end before it takes the callback away.
    SDL_SetAudioStreamGetCallback(o->stream, nullptr, nullptr);
    SDL_DestroyAudioStream(o->stream);
    o->stream = nullptr;
    g_queue_ms = 0;
}

// with no device the mix still runs at its rate, so the title's sounds play out and end
void RenderUnheard(Output* o) {
    auto start = std::chrono::steady_clock::now();
    for (uint32_t done = 0; done < kRetryBlocks;) {
        auto due = std::chrono::steady_clock::now() - start;
        for (; done < kRetryBlocks && done * std::chrono::milliseconds(10) < due; done++) {
            if (!g_paused) o->render(o->mix, kFrames);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace

// The device is always opened as a stereo pair, so the mixer never makes the 5.1 mix.
bool IsSurround() { return false; }

bool IsMono() { return g_mode == kOutputMono; }

void SetOutputMode(uint32_t mode) { g_mode = mode; }

void SetPaused(bool paused) { g_paused = paused; }

void StartOutput(std::function<void(float*, uint32_t)> render) {
    auto* o = new Output;
    o->render = std::move(render);
    const char* mute = std::getenv("XBE_MUTE");
    o->muted = mute && mute[0] && std::strcmp(mute, "0") != 0;
    std::promise<void> opened;
    std::future<void> known = opened.get_future();
    std::thread([o, opened = std::move(opened)]() mutable {
        bool sdl = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (!sdl) LOGE("audio: SDL audio failed to start, no sound: %s", SDL_GetError());
        else Open(o);
        opened.set_value();
        for (;;) {
            if (!o->stream) {
                RenderUnheard(o);
                if (sdl) Open(o);
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            bool paused = g_paused;
            if (paused != o->paused) {
                bool changed = paused ? SDL_PauseAudioStreamDevice(o->stream) : SDL_ResumeAudioStreamDevice(o->stream);
                if (!changed) {
                    Close(o);
                    Open(o);
                    continue;
                }
                o->paused = paused;
                o->last_pull_ns = SDL_GetTicksNS();
            }
            if (paused) continue;
            // A device that went away with no other to move to stops pulling.
            // The pull is read before the clock, and a pull newer than the clock reading is no lost device.
            uint64_t last = o->last_pull_ns;
            uint64_t now = SDL_GetTicksNS();
            if (now > last && now - last > 1'000'000'000ull) {
                LOGR("audio: output device lost, reopening");
                Close(o);
                Open(o);
            }
        }
    }).detach();
    known.wait();
}

}  // namespace audio
