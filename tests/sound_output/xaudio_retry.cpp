#include "../../runtime/audio/xaudio2.cpp"

#include <algorithm>
#include <cstdio>

void logx::Write(Level, const char*, ...) {}

namespace {

using namespace std::chrono_literals;

void Require(bool condition, const char* why) {
    if (condition) return;
    std::fprintf(stderr, "FAIL %s\n", why);
    std::exit(1);
}

struct Voice {
    enum class Failure { Start, Submit, None };
    Failure failure;
    uint32_t submissions = 0;

    HRESULT Start() { return failure == Failure::Start ? E_FAIL : S_OK; }
    HRESULT Stop() { return S_OK; }
    void GetState(XAUDIO2_VOICE_STATE* state, uint32_t) { state->BuffersQueued = 0; }
    HRESULT SubmitSourceBuffer(const XAUDIO2_BUFFER* block) {
        ++submissions;
        Require(block->AudioBytes == audio::kFrames * audio::kChannels * sizeof(float),
                "submission must keep the device block size");
        if (failure == Failure::Submit) return E_FAIL;
        audio::g_device.lost = true;
        return S_OK;
    }
};

void FailedVoice(Voice::Failure failure, uint32_t expected_submissions) {
    Voice voice{failure};
    uint32_t mixed = 0;
    auto render = [&](float* out, uint32_t frames) {
        Require(frames == audio::kFrames, "fallback changed the mixer block size");
        std::fill_n(out, frames * audio::kChannels, 0.0f);
        ++mixed;
    };
    auto started = std::chrono::steady_clock::now();
    bool closed = false;
    audio::RunOutputCycle(&voice, [] {}, [&] {
        Require(voice.submissions == expected_submissions && mixed == expected_submissions,
                "a failed voice must stop pumping immediately");
        closed = true;
    }, render);
    Require(closed, "failed voice must close before retry");
    Require(std::chrono::steady_clock::now() - started >= 950ms, "failed voice retry interval is too short");
    Require(mixed == audio::kRetryBlocks, "retry advanced too few or too many mixer blocks");
    Require(audio::g_queue_ms == 0, "retry must clear the discarded queue depth");
    Voice recovered{Voice::Failure::None};
    Require(audio::Pump(recovered, [] {}, render) == 0 && recovered.submissions == 1,
            "a fresh voice must submit after retry");
    audio::g_device.lost = false;
}

}

int main() {
    FailedVoice(Voice::Failure::Start, 0);
    FailedVoice(Voice::Failure::Submit, 1);
    audio::SetPaused(true);
    audio::RunOutputCycle(static_cast<Voice*>(nullptr), [] {}, [] {},
                          [](float*, uint32_t) { Require(false, "paused fallback rendered"); });
    std::puts("start failure, submission failure, retry recovery and paused fallback passed");
}
