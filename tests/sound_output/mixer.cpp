#include "../../runtime/xdk/dsound.cpp"

#include <array>
#include <cstdio>

namespace {

uint8_t guest[4096]{};
constexpr uint32_t kSample = 1024;
constexpr uint32_t kOutput = 512;
constexpr uint32_t kPacket = 544;
constexpr uint32_t kCompleted = 576;
constexpr uint32_t kStatus = 580;
constexpr uint32_t kVoice = 1;

void Require(bool condition, const char* why) {
    if (condition) return;
    std::fprintf(stderr, "FAIL %s\n", why);
    std::exit(1);
}

Voice& NewVoice(bool stream) {
    g_voices.clear();
    Voice& v = g_voices[kVoice];
    v.obj = kVoice;
    v.stream = stream;
    v.data = kSample;
    v.bytes = v.play_len = v.loop_len = 256;
    return v;
}

template <class Args, class Function>
uint32_t CallVoice(Function call, Voice& v, std::initializer_list<uint32_t> words) {
    X86Context ctx{};
    ctx.esp = 64;
    uint32_t i = 0;
    for (uint32_t word : words) W32(ctx.esp + 4 + i++ * 4, word);
    return call(v, Args{ctx});
}

void CheckPcm(uint32_t count, uint32_t first, uint32_t audible) {
    std::array<float, 65 * audio::kChannels + 2> out;
    out.fill(-1.0f);
    Render(out.data() + 1, count);
    Require(out.front() == -1.0f && out[1 + count * audio::kChannels] == -1.0f,
            "render writes outside the requested frame span");
    for (uint32_t i = 0; i < count; ++i) {
        float pcm = i < audible ? float(first + i + 1) / 128.0f : 0.0f;
        for (uint32_t c = 0; c < audio::kChannels; ++c) {
            float expected = c < 2 ? pcm : 0.0f;
            Require(out[1 + i * audio::kChannels + c] == expected, "PCM or silence differs from the fixture");
        }
    }
}

void BufferReference() {
    Voice& v = NewVoice(false);
    CallVoice<hle_args_IDirectSoundBuffer_PlayEx>(buf_PlayEx, v, {kVoice, 0, 0, 1});
    CheckPcm(1, 0, 1);
    CheckPcm(32, 1, 32);
    CheckPcm(33, 33, 33);
    Require(v.pos == 66, "short, exact and partial blocks must advance by their frame count");
    CallVoice<hle_args_IDirectSoundBuffer_Pause>(buf_Pause, v, {kVoice, 1});
    CheckPcm(33, 0, 0);
    Require(v.pos == 66, "pause advanced the playback cursor");
    CallVoice<hle_args_IDirectSoundBuffer_Pause>(buf_Pause, v, {kVoice, 0});
    CheckPcm(1, 66, 1);
    CallVoice<hle_args_IDirectSoundBuffer_GetCurrentPosition>(buf_GetCurrentPosition, v, {kVoice, kOutput, kOutput + 4});
    Require(R32(kOutput) == 134 && R32(kOutput + 4) == 198, "write cursor must lead by 32 samples");
    CallVoice<hle_args_IDirectSoundBuffer_Lock>(buf_Lock, v,
        {kVoice, 0, 80, kOutput, kOutput + 4, kOutput + 8, kOutput + 12, 1});
    Require(R32(kOutput) == kSample + 198 && R32(kOutput + 4) == 58 &&
            R32(kOutput + 8) == kSample && R32(kOutput + 12) == 22, "write-cursor lock must split at the buffer end");
    CallVoice<hle_args_IDirectSoundBuffer_Lock>(buf_Lock, v,
        {kVoice, 64, 0, kOutput, kOutput + 4, kOutput + 8, kOutput + 12, 2});
    Require(R32(kOutput) == kSample + 64 && R32(kOutput + 4) == 192 &&
            R32(kOutput + 8) == kSample && R32(kOutput + 12) == 64, "entire-buffer lock must cover every byte");
    v.freq = 24000;
    CheckPcm(1, 67, 1);
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    Require(v.pos == 67, "stop must retain the whole sample position");
    CheckPcm(1, 0, 0);
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 1});
    CheckPcm(1, 67, 1);
    v.loop_start = 50;
    v.loop_len = 80;
    v.pos = 60;
    CallVoice<hle_args_IDirectSoundBuffer_GetCurrentPosition>(buf_GetCurrentPosition, v, {kVoice, kOutput, kOutput + 4});
    Require(R32(kOutput + 4) == 74, "write cursor must match the library inside a nonzero loop");
    CallVoice<hle_args_IDirectSoundBuffer_Lock>(buf_Lock, v,
        {kVoice, 0, 8, kOutput, kOutput + 4, 0, 0, 1});
    Require(R32(kOutput) == kSample + 74 && R32(kOutput + 4) == 8,
            "lock must use the nonzero loop write cursor");
    auto cursor = [&](uint32_t expected, const char* why) {
        CallVoice<hle_args_IDirectSoundBuffer_GetCurrentPosition>(buf_GetCurrentPosition, v, {kVoice, kOutput, kOutput + 4});
        Require(R32(kOutput + 4) == expected, why);
    };
    v.pos = 25;
    cursor(84, "loop start must be included");
    v.pos = 65;
    cursor(194, "loop end must be excluded");
    v.pos = 60;
    CallVoice<hle_args_IDirectSoundBuffer_Pause>(buf_Pause, v, {kVoice, 1});
    cursor(74, "paused playback must retain its write lead");
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    cursor(120, "stopped playback must report no write lead");
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    cursor(184, "non-looping playback must use the linear write lead");
}

void StreamReference() {
    Voice& v = NewVoice(true);
    W32(kPacket, kSample);
    W32(kPacket + 4, 66);
    W32(kPacket + 8, kCompleted);
    W32(kPacket + 12, kStatus);
    W32(kPacket + 16, 0);
    CallVoice<hle_args_CDirectSoundStream_Process>(str_Process, v, {kVoice, kPacket, 0});
    Require(R32(kStatus) == kPacketPending && R32(kCompleted) == 0, "packet was not pending");
    CallVoice<hle_args_CDirectSoundStream_GetStatus>(str_GetStatus, v, {kVoice, kOutput});
    Require(R32(kOutput) == 0x10000, "a full active stream must report playing");
    CheckPcm(32, 0, 32);
    CallVoice<hle_args_CDirectSoundStream_Pause>(str_Pause, v, {kVoice, 1});
    CheckPcm(1, 0, 0);
    Require(v.pos == 32 && R32(kStatus) == kPacketPending, "pause consumed a packet");
    CallVoice<hle_args_CDirectSoundStream_GetStatus>(str_GetStatus, v, {kVoice, kOutput});
    Require(R32(kOutput) == 0x20000, "a paused stream must report paused");
    CallVoice<hle_args_CDirectSoundStream_Pause>(str_Pause, v, {kVoice, 0});
    CheckPcm(1, 32, 1);
    Require(R32(kStatus) == 0 && R32(kCompleted) == 66, "packet completion differs");
    CallVoice<hle_args_CDirectSoundStream_GetStatus>(str_GetStatus, v, {kVoice, kOutput});
    Require(R32(kOutput) == 0x60001, "a dry active stream must report paused, starved and accepting input");
    CallVoice<hle_args_CDirectSoundStream_Process>(str_Process, v, {kVoice, kPacket, 0});
    Require(dsound::StreamPlaying(kVoice), "a refilled stream must resume");
    dsound::StopStream(kVoice);
    CheckPcm(33, 0, 0);
    Require(!dsound::StreamPlaying(kVoice) && v.pos == 0 && R32(kStatus) == kPacketPending,
            "stop must hold a stream and retain its pending packet");
    CallVoice<hle_args_CDirectSoundStream_Flush>(str_Flush, v, {kVoice});
    Require(v.packets.empty() && R32(kStatus) == kFlushed, "flush must complete a stopped packet as aborted");
    CallVoice<hle_args_CDirectSoundStream_Process>(str_Process, v, {kVoice, kPacket, 0});
    CheckPcm(33, 0, 33);
    Require(R32(kStatus) == 0 && R32(kCompleted) == 66, "a stream must restart after stop and flush");
}

void GainRampReference() {
    Voice& v = NewVoice(false);
    v.data = 2048;
    v.bytes = v.play_len = v.loop_len = 1200;
    for (uint32_t i = 0; i < 600; ++i) W16(v.data + 2 * i, 16384);
    v.playing = v.looping = true;
    std::array<float, 480 * audio::kChannels> out{};
    Render(out.data(), 480);
    Require(out.front() == 0.5f, "constant input must begin at its full gain");
    v.volume = 0;
    Render(out.data(), 480);
    for (uint32_t i = 0; i < 480; ++i) {
        float expected = 0.5f * (479 - i) / 480.0f;
        Require(std::abs(out[i * audio::kChannels] - expected) < 0.00001f,
                "gain must ramp across all 480 frames, including mixer slice boundaries");
    }
    Render(out.data(), 1);
    Require(out.front() == 0, "gain must stay at zero on the next render");
}

}

uint8_t* kernel::g_base = guest;
const xbe::Image* kernel::g_image = nullptr;
kernel::ObjectRef kernel::FromHandle(uint32_t) { std::abort(); }
int32_t kernel::SetEvent(Object&) { std::abort(); }
void kernel::StartHostThread(const char*, std::function<void(X86Context&)>) { std::abort(); }
uint32_t kernel::CallGuest(X86Context&, uint32_t, const uint32_t*, size_t) { std::abort(); }
std::string kernel::ReadCString(uint32_t, size_t) { std::abort(); }
bool kernel::ReadGameFile(const std::string&, std::vector<uint8_t>&) { std::abort(); }
X86Func* dispatch::Find(uint32_t) { std::abort(); }
uint32_t mem::AllocSystem(uint32_t, uint32_t) { std::abort(); }
void mem::FreeSystem(uint32_t) { std::abort(); }
uint32_t mem::AllocContiguous(uint32_t, uint32_t, uint32_t, uint32_t) { std::abort(); }
void mem::FreeContiguous(uint32_t) { std::abort(); }
void logx::Write(Level, const char*, ...) { std::abort(); }
void logx::Flush() { std::abort(); }
void audio::StartOutput(std::function<void(float*, uint32_t)>) { std::abort(); }
bool audio::IsMono() { return false; }
bool audio::IsSurround() { return false; }
bool dsp::Loaded() { return false; }
void dsp::Run(float*, uint32_t) { std::abort(); }
void dsp::SetListener(const float*) { std::abort(); }
void dsp::Load(const std::vector<uint8_t>&, size_t, const std::vector<uint32_t>&, int) { std::abort(); }

int main() {
    for (uint32_t i = 0; i < 128; ++i) W16(kSample + i * 2, uint16_t((i + 1) * 256));
    BufferReference();
    StreamReference();
    GainRampReference();
    std::puts("synthetic PCM and packet reference passed");
}
