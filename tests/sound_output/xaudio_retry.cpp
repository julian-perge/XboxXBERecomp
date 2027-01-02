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
    enum class Failure { Start, Stop, Submit, AfterOne, None };
    Failure failure;
    uint32_t submissions = 0;
    bool pause_on_loss = false;
    float last_sample = 0;

    HRESULT Start() { return failure == Failure::Start ? E_FAIL : S_OK; }
    HRESULT Stop() {
        if (failure != Failure::Stop) return S_OK;
        audio::SetPaused(false);
        return E_FAIL;
    }
    void GetState(XAUDIO2_VOICE_STATE* state, uint32_t) {
        if (failure == Failure::Stop) {
            audio::SetPaused(true);
            state->BuffersQueued = 3;
        } else {
            state->BuffersQueued = 0;
        }
    }
    HRESULT SubmitSourceBuffer(const XAUDIO2_BUFFER* block) {
        ++submissions;
        Require(block->AudioBytes == audio::kFrames * audio::kChannels * sizeof(float),
                "submission must keep the device block size");
        std::memcpy(&last_sample, block->pAudioData, sizeof(last_sample));
        if (failure == Failure::Submit) return E_FAIL;
        if (failure == Failure::AfterOne) return submissions == 1 ? S_OK : E_FAIL;
        if (pause_on_loss) audio::SetPaused(true);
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
    std::vector<float> pending;
    audio::RunOutputCycle(&voice, [] {}, [&] {
        Require(voice.submissions == expected_submissions && mixed == expected_submissions,
                "a failed voice must stop pumping immediately");
        closed = true;
    }, pending, render);
    Require(closed, "failed voice must close before retry");
    Require(std::chrono::steady_clock::now() - started >= 950ms, "failed voice retry interval is too short");
    Require(mixed == audio::kRetryBlocks && pending.empty(), "retry advanced too few or too many mixer blocks");
    Require(audio::g_queue_ms == 0, "retry must clear the discarded queue depth");
    Voice recovered{Voice::Failure::None};
    audio::RunOutputCycle(&recovered, [] {}, [] {}, pending, render);
    Require(recovered.submissions == 1 && mixed == audio::kRetryBlocks + 1,
            "a fresh voice must submit after retry");
    audio::g_device.lost = false;
}

void LostVoiceReopensBeforeSilentMixing() {
    Voice lost{Voice::Failure::None};
    uint32_t mixed = 0;
    bool closed = false;
    std::vector<float> pending;
    auto render = [&](float*, uint32_t) { ++mixed; };
    audio::RunOutputCycle(&lost, [] {}, [&] { closed = true; }, pending, render);
    Require(closed && lost.submissions == 1 && mixed == 1,
            "a working voice must reopen after loss before silent mixing");
    audio::g_device.lost = false;
    Voice lost_while_paused{Voice::Failure::None, 0, true};
    audio::RunOutputCycle(&lost_while_paused, [] {}, [] {}, pending, render);
    Require(lost_while_paused.submissions == 1 && mixed == 2 && audio::g_paused,
            "loss while paused must preserve pause and reopen without advancing");
    audio::g_device.lost = false;
    audio::SetPaused(false);
    audio::RunOutputCycle(static_cast<Voice*>(nullptr), [] {}, [] {}, pending, render);
    Require(mixed == 2 + audio::kRetryBlocks, "an unavailable replacement must use the silent retry cadence");
    Voice recovered{Voice::Failure::None};
    audio::RunOutputCycle(&recovered, [] {}, [] {}, pending, render);
    Require(recovered.submissions == 1 && mixed == 3 + audio::kRetryBlocks,
            "recovery after a failed reopen must advance one new block");
    audio::g_device.lost = false;
}

void RejectedBlockSurvivesAnImmediateReopen() {
    Voice failed{Voice::Failure::AfterOne};
    uint32_t mixed = 0;
    std::vector<float> pending;
    auto render = [&](float* out, uint32_t frames) {
        std::fill_n(out, frames * audio::kChannels, float(++mixed));
    };
    audio::RunOutputCycle(&failed, [] {}, [] {}, pending, render);
    Require(mixed == 2 && !pending.empty(), "an established voice must carry a rejected block into its replacement");
    Voice recovered{Voice::Failure::None};
    audio::RunOutputCycle(&recovered, [] {}, [] {}, pending, render);
    Require(recovered.submissions == 1 && recovered.last_sample == 2 && mixed == 2 && pending.empty(),
            "a replacement must submit the rejected block without advancing it twice");
    audio::g_device.lost = false;
}

}

int main() {
    LostVoiceReopensBeforeSilentMixing();
    RejectedBlockSurvivesAnImmediateReopen();
    FailedVoice(Voice::Failure::Start, 0);
    FailedVoice(Voice::Failure::Stop, 0);
    FailedVoice(Voice::Failure::Submit, 1);
    audio::SetPaused(true);
    std::vector<float> pending;
    audio::RunOutputCycle(static_cast<Voice*>(nullptr), [] {}, [] {}, pending,
                          [](float*, uint32_t) { Require(false, "paused fallback rendered"); });
    std::puts("start failure, submission failure, retry recovery and paused fallback passed");
}
