// mixer output through XAudio2
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <xaudio2.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <optional>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {

// the console's stereo downmix in the DOLBY image: centre and back pair at -3 dB, no sub
constexpr float kCentreFold = 0.707f;
constexpr float kBackFold = 0.707f;
constexpr DWORD kFront = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY;
constexpr DWORD kBack = SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
constexpr DWORD kSide = SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
// the speaker of each source channel, in the bins' order
constexpr DWORD kSourceSpeaker[kChannels] = {SPEAKER_FRONT_LEFT, SPEAKER_FRONT_RIGHT, SPEAKER_FRONT_CENTER,
                                             SPEAKER_LOW_FREQUENCY, SPEAKER_BACK_LEFT, SPEAKER_BACK_RIGHT};

std::atomic<bool> g_surround{false};
std::atomic<bool> g_mono{false};
std::atomic<uint32_t> g_mode{kOutputAuto};
std::atomic<bool> g_mode_changed{false};
std::atomic<bool> g_paused{false};

// XAudio2 stops for good once its device goes (unplugged, an HDMI display changing mode)
struct DeviceWatch : IXAudio2EngineCallback {
    std::atomic<bool> lost{false};
    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { lost = true; }
};
DeviceWatch g_device;

// XBE_MUTE set and not 0: no sound output, for a test run on a PC that somebody uses
bool Muted() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_MUTE");
        return v && v[0] && std::strcmp(v, "0") != 0;
    }();
    return on;
}

constexpr uint32_t kFrames = kRate / 100;  // 10 ms
constexpr uint32_t kRetryBlocks = 100;     // a second between tries to open a device

struct Output {
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
};

// the master's speakers have a centre, a sub and a back or side pair
bool HasSurround(DWORD mask) {
    bool back = (mask & kBack) == kBack;
    bool side = (mask & kSide) == kSide;
    return (mask & kFront) == kFront && (back || side);
}

bool WantSurround(uint32_t mode, DWORD mask) {
    if (mode == kOutputAuto) return HasSurround(mask);
    return mode == kOutputSurround;
}

WAVEFORMATEXTENSIBLE MixFormat() {
    // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: ksmedia.h needs ks.h, which breaks GUID_NULL
    static const GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = kChannels;
    wf.Format.nSamplesPerSec = kRate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = kChannels * sizeof(float);
    wf.Format.nAvgBytesPerSec = kRate * kChannels * sizeof(float);
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = kFront | kBack;
    wf.SubFormat = kFloat;
    return wf;
}

// output index of a speaker in a channel mask, outputs follow the mask's bit order
int OutputOf(DWORD mask, DWORD speaker) {
    if (!(mask & speaker)) return -1;
    DWORD below = mask & (speaker - 1);
    int index = 0;
    for (; below; below &= below - 1) index++;
    return index;
}

// every source channel on its own speaker, the back pair on the side pair when the master has no back pair
std::vector<float> SurroundMatrix(DWORD mask, uint32_t outputs) {
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool no_back = (mask & kBack) != kBack;
    for (uint32_t s = 0; s < kChannels; s++) {
        DWORD speaker = kSourceSpeaker[s];
        if (no_back && speaker == SPEAKER_BACK_LEFT) speaker = SPEAKER_SIDE_LEFT;
        if (no_back && speaker == SPEAKER_BACK_RIGHT) speaker = SPEAKER_SIDE_RIGHT;
        int o = OutputOf(mask, speaker);
        if (o >= 0) m[o * kChannels + s] = 1.0f;
    }
    return m;
}

// L = FL + kCentreFold C + kBackFold BL and R = FR + kCentreFold C + kBackFold BR without the sub, on the first two
// outputs. Mono, or a mono master, hears the average of the two, as the console's mono downmix.
std::vector<float> FoldToStereo(uint32_t outputs, bool mono) {
    static const float kLeft[kChannels] = {1, 0, kCentreFold, 0, kBackFold, 0};
    static const float kRight[kChannels] = {0, 1, kCentreFold, 0, 0, kBackFold};
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool average = mono || outputs == 1;
    for (uint32_t s = 0; s < kChannels; s++) {
        float left = kLeft[s];
        float right = kRight[s];
        if (average) {
            left = (kLeft[s] + kRight[s]) * 0.5f;
            right = left;
        }
        m[s] = left;
        if (outputs > 1) m[kChannels + s] = right;
    }
    return m;
}

uint32_t MasterOutputs(IXAudio2MasteringVoice* master) {
    XAUDIO2_VOICE_DETAILS details{};
    master->GetVoiceDetails(&details);
    return details.InputChannels;
}

DWORD MasterMask(IXAudio2MasteringVoice* master, uint32_t outputs) {
    DWORD mask = 0;
    master->GetChannelMask(&mask);
    // a stereo device that names no speakers is the front pair
    if (!mask && outputs == 2) mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return mask;
}

const char* OutputName() {
    if (g_mono) return "mono";
    return g_surround ? "5.1" : "stereo";
}

void ApplyMatrix(Output& out) {
    uint32_t outputs = MasterOutputs(out.master);
    DWORD mask = MasterMask(out.master, outputs);
    uint32_t mode = g_mode;
    g_surround = WantSurround(mode, mask);
    g_mono = mode == kOutputMono;
    // a 5.1 mix on a device without 5.1 speakers is folded to stereo
    bool own_speakers = g_surround && HasSurround(mask);
    std::vector<float> m = own_speakers ? SurroundMatrix(mask, outputs) : FoldToStereo(outputs, g_mono);
    out.voice->SetOutputMatrix(out.master, kChannels, outputs, m.data());
    LOGR("audio: %s output, %u device channels%s", OutputName(), outputs, Muted() ? ", XBE_MUTE" : "");
}

void Close(Output& out) {
    if (out.voice) out.voice->DestroyVoice();
    if (out.master) out.master->DestroyVoice();
    if (out.xa) out.xa->Release();
    out = Output{};
}

std::optional<Output> Open() {
    g_device.lost = false;
    Output out;
    WAVEFORMATEXTENSIBLE wf = MixFormat();
    bool ok = SUCCEEDED(XAudio2Create(&out.xa, 0, XAUDIO2_DEFAULT_PROCESSOR));
    ok = ok && SUCCEEDED(out.xa->RegisterForCallbacks(&g_device));
    ok = ok && SUCCEEDED(out.xa->CreateMasteringVoice(&out.master));
    ok = ok && SUCCEEDED(out.xa->CreateSourceVoice(&out.voice, &wf.Format));
    // The mixer keeps running at its rate, so a muted test run has the timing of a run with sound.
    if (ok && Muted()) ok = SUCCEEDED(out.master->SetVolume(0.0f));
    if (!ok) {
        Close(out);
        return std::nullopt;
    }
    ApplyMatrix(out);
    return out;
}

// with no device the mix still runs at its rate, so the title's sounds play out and end
void RenderUnheard(const std::function<void(float*, uint32_t)>& render, uint32_t rendered) {
    std::vector<float> buf(kFrames * kChannels);
    auto start = std::chrono::steady_clock::now();
    for (uint32_t done = 0; done < kRetryBlocks;) {
        auto due = std::chrono::steady_clock::now() - start;
        for (; done < kRetryBlocks && done * std::chrono::milliseconds(10) < due; done++) {
            if (done >= rendered && !g_paused) render(buf.data(), kFrames);
        }
        Sleep(2);
    }
}

constexpr uint32_t kMinQueued = 3;
constexpr uint32_t kMaxQueued = 10;
constexpr uint32_t kSlots = kMaxQueued + 1;
constexpr uint32_t kSamples = kFrames * kChannels;

bool Pump(auto& voice, auto update_matrix, std::vector<float>& bufs, std::vector<float>& pending,
          const std::function<void(float*, uint32_t)>& render) {
    uint32_t depth = kMinQueued;
    bool full = false;
    bool stopped = true;
    bool progressed = false;
    for (uint32_t slot = 0;;) {
        if (g_device.lost) return progressed;
        if (g_mode_changed.exchange(false)) update_matrix();
        bool paused = g_paused;
        if (paused != stopped) {
            HRESULT result = paused ? voice.Stop() : voice.Start();
            if (FAILED(result)) return progressed;
            stopped = paused;
        }
        if (stopped) {
            Sleep(10);
            continue;
        }
        XAUDIO2_VOICE_STATE st;
        voice.GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (st.BuffersQueued >= depth) full = true;
        if (full && !st.BuffersQueued) {
            full = false;
            ++g_starved;
            if (depth < kMaxQueued) ++depth;
        }
        if (st.BuffersQueued >= depth) {
            Sleep(2);
            continue;
        }
        float* b = &bufs[slot * kSamples];
        g_queue_ms = st.BuffersQueued * kFrames * 1000 / kRate;
        XAUDIO2_BUFFER xb{};
        xb.AudioBytes = kSamples * sizeof(float);
        if (pending.empty()) render(b, kFrames);
        else std::memcpy(b, pending.data(), xb.AudioBytes);
        xb.pAudioData = reinterpret_cast<const BYTE*>(b);
        if (FAILED(voice.SubmitSourceBuffer(&xb))) {
            if (pending.empty()) pending.assign(b, b + kSamples);
            return progressed;
        }
        pending.clear();
        progressed = true;
        slot = (slot + 1) % kSlots;
    }
}

void RunOutputCycle(auto* voice, auto update_matrix, auto close, std::vector<float>& pending,
                    const std::function<void(float*, uint32_t)>& render) {
    if (voice) {
        std::vector<float> bufs(kSlots * kSamples);
        bool progressed = Pump(*voice, update_matrix, bufs, pending, render);
        close();
        g_queue_ms = 0;
        if (progressed) {
            LOGR("audio: output stopped, reopening");
            return;
        }
        LOGR("audio: output stopped, retrying after silent playback");
    }
    uint32_t rendered = pending.empty() ? 0u : 1u;
    pending.clear();
    RenderUnheard(render, rendered);
}

}  // namespace

bool IsSurround() { return g_surround; }

bool IsMono() { return g_mono; }

void SetOutputMode(uint32_t mode) {
    if (g_mode.exchange(mode) != mode) g_mode_changed = true;
}

void SetPaused(bool paused) { g_paused = paused; }

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::promise<void> opened;
    std::future<void> known = opened.get_future();
    std::thread([render, opened = std::move(opened)]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::optional<Output> out = Open();
        opened.set_value();
        if (!out) LOGE("audio: XAudio2 unavailable, no sound");
        std::vector<float> pending;
        for (;;) {
            RunOutputCycle(out ? out->voice : nullptr, [&] { ApplyMatrix(*out); }, [&] { Close(*out); }, pending, render);
            out = Open();
        }
    }).detach();
    known.wait();
}

}  // namespace audio
