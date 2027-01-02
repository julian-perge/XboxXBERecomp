#include "../../runtime/xdk/dsound.cpp"
#include "../../runtime/xdk/hrtf.h"

#include <array>
#include <cstdio>
#include <string_view>

namespace {

uint8_t guest[4096]{};
constexpr uint32_t kSample = 1024;
constexpr uint32_t kOutput = 512;
constexpr uint32_t kPacket = 544;
constexpr uint32_t kCompleted = 576;
constexpr uint32_t kStatus = 580;
constexpr uint32_t kVoice = 1;
constexpr uint32_t kObject = 256;
constexpr uint32_t kFormat = 736;
constexpr uint32_t kPairs = 800;
constexpr uint32_t kEventHandle = 9;
constexpr uint32_t kCallback = 35;
constexpr uint32_t kCells = 640;
constexpr uint32_t kLengthSentinel = 0x12345678;
constexpr uint32_t kStatusSentinel = 0x87654321;
kernel::ObjectRef event = std::make_shared<kernel::Object>(kernel::ObjType::Event);
uint32_t events = 0;
std::vector<std::pair<uint32_t, uint32_t>> callbacks;
bool reenter = false;
bool reuse_flushed_cells = false;
bool effects_image_present = false;
bool surround = false;
uint32_t released = 0;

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

uint32_t CallStream(X86Func* call, std::initializer_list<uint32_t> words) {
    X86Context ctx{};
    ctx.esp = 64;
    uint32_t i = 0;
    for (uint32_t word : words) W32(ctx.esp + 4 + i++ * 4, word);
    call(ctx, guest);
    return ctx.eax;
}

uint32_t SubmitPacket(uint32_t voice, uint32_t slot, uint32_t frames, uint32_t context) {
    uint32_t cells = kCells + slot * 8;
    W32(cells, kLengthSentinel);
    W32(cells + 4, kStatusSentinel);
    W32(kPacket, kSample);
    W32(kPacket + 4, frames * 2);
    W32(kPacket + 8, cells);
    W32(kPacket + 12, cells + 4);
    W32(kPacket + 16, context);
    return CallStream(GUEST(CDirectSoundStream_Process), {voice, kPacket, 0});
}

void PacketCells(uint32_t slot, uint32_t length, uint32_t status, const char* why) {
    Require(R32(kCells + slot * 8) == length && R32(kCells + slot * 8 + 4) == status, why);
}

uint32_t StreamStatus(uint32_t voice) {
    Require(CallStream(GUEST(CDirectSoundStream_GetStatus), {voice, kOutput}) == 0, "stream status failed");
    return R32(kOutput);
}

void DoWork() { CallStream(GUEST(DirectSoundDoWork), {}); }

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
    Require(R32(kStatus) == kPacketPending && R32(kCompleted) == 0, "exact end rendered before the packet was published");
    DoWork();
    Require(R32(kStatus) == 0 && R32(kCompleted) == 66, "packet completion differs");
    CallVoice<hle_args_CDirectSoundStream_GetStatus>(str_GetStatus, v, {kVoice, kOutput});
    Require(R32(kOutput) == 0x60001, "a dry active stream must report paused, starved and accepting input");
    CallVoice<hle_args_CDirectSoundStream_Process>(str_Process, v, {kVoice, kPacket, 0});
    Require(dsound::StreamPlaying(kVoice), "a refilled stream must resume");
    dsound::StopStream(kVoice);
    CheckPcm(33, 0, 0);
    Require(!dsound::StreamPlaying(kVoice) && v.pos == 0 && R32(kStatus) == kPacketPending,
            "stop must hold a stream and retain its pending packet");
    CallStream(GUEST(CDirectSoundStream_Flush), {kVoice});
    Require(v.packets.empty() && R32(kStatus) == kFlushed, "flush must complete a stopped packet as aborted");
    CallVoice<hle_args_CDirectSoundStream_Process>(str_Process, v, {kVoice, kPacket, 0});
    CallStream(GUEST(CDirectSoundStream_Discontinuity), {kVoice});
    CheckPcm(33, 0, 33);
    Require(!dsound::StreamPlaying(kVoice) && R32(kStatus) == kPacketPending,
            "discontinuity must end at the packet boundary without publishing it early");
    DoWork();
    Require(R32(kStatus) == 0 && R32(kCompleted) == 66, "a stream must restart after stop and flush");
}

void PacketCapacityReference() {
    for (uint32_t capacity : {1u, 2u}) {
        Voice& voice = NewVoice(true);
        voice.max_packets = capacity;
        events = 0;
        Require(SubmitPacket(kVoice, 0, 1, kEventHandle) == 0, "first packet was refused");
        if (capacity == 2) Require(SubmitPacket(kVoice, 1, 2, kEventHandle) == 0, "second slot was refused");
        Require(SubmitPacket(kVoice, 2, 1, kEventHandle) == kInvalidCall, "a full stream accepted another packet");
        PacketCells(2, kLengthSentinel, kStatusSentinel, "refusal modified packet output cells");
        CheckPcm(1, 0, 1);
        PacketCells(0, 0, kPacketPending, "the last audio frame must leave completion for DoWork");
        Require(events == 0 && (StreamStatus(kVoice) & 1) == 0, "an untold packet freed a slot or signaled early");
        Require(SubmitPacket(kVoice, 2, 1, kEventHandle) == kInvalidCall, "an untold packet stopped counting toward capacity");
        PacketCells(2, kLengthSentinel, kStatusSentinel, "refusal after rendering modified packet output cells");
        DoWork();
        PacketCells(0, 2, 0, "DoWork did not publish the consumed packet");
        Require(events == 1 && (StreamStatus(kVoice) & 1), "event delivery must release one slot");
        Require(SubmitPacket(kVoice, 2, 1, kEventHandle) == 0, "retry after DoWork was refused");
        CallStream(GUEST(CDirectSoundStream_Flush), {kVoice});
        PacketCells(2, 2, kFlushed, "flush did not publish the aborted packet length");
        DoWork();
        Require(events == capacity + 1 && callbacks.empty(), "events and callbacks must be distinct and delivered once");
    }
}

void CallbackReference() {
    Voice& first = NewVoice(true);
    first.callback = kCallback;
    first.max_packets = 2;
    Voice& sibling = g_voices[2];
    sibling.obj = 2;
    sibling.stream = true;
    sibling.callback = kCallback;
    sibling.max_packets = 2;
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0 && SubmitPacket(kVoice, 1, 1, 1) == 0, "first stream did not queue two packets");
    Require(SubmitPacket(2, 2, 1, 2) == 0 && SubmitPacket(2, 3, 4, 3) == 0, "sibling did not queue two packets");
    float out[2 * audio::kChannels]{};
    Render(out, 2);
    uint32_t events_before = events;
    reenter = true;
    DoWork();
    reenter = false;
    Require(callbacks == std::vector<std::pair<uint32_t, uint32_t>>{{0, 0}, {2, 0}, {3, kFlushed}, {1, 0}},
            "reentrant flush and release must drain their own packets in order");
    Require(released == 1 && Find(kVoice) == nullptr, "reentrant release did not free the original voice");
    PacketCells(3, 8, kFlushed, "reentrant flush did not publish the sibling packet");
    DoWork();
    Require(callbacks.size() == 4, "a later DoWork delivered a packet twice");
    Require(events == events_before, "callback delivery must not signal an event");
}

void FallbackReuseReference() {
    NewVoice(true);
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0, "fallback fixture could not submit its first packet");
    CheckPcm(1, 0, 1);
    PacketCells(0, 0, kPacketPending, "fallback fixture did not leave a completion pending");
    struct UnlockProbe {
        std::unique_lock<std::recursive_mutex> inner{g_lock};
        void unlock() {
            inner.unlock();
            PacketCells(0, 2, 0, "fallback freed a slot before publishing its old cells");
            Require(SubmitPacket(kVoice, 0, 10, 0) == 0, "fallback did not free its completed packet slot");
        }
        void lock() { inner.lock(); }
    } lock;
    X86Context ctx{};
    DrainDone(ctx, lock);
    PacketCells(0, 0, kPacketPending, "fallback overwrote the reused cells");
}

void FlushReuseReference() {
    Voice& voice = NewVoice(true);
    voice.max_packets = 2;
    voice.callback = kCallback;
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0 && SubmitPacket(kVoice, 1, 1, 1) == 0,
            "multi-packet flush fixture could not submit both packets");
    reuse_flushed_cells = true;
    Require(CallStream(GUEST(CDirectSoundStream_Flush), {kVoice}) == 0, "multi-packet flush failed");
    reuse_flushed_cells = false;
    DoWork();
    Require(callbacks == std::vector<std::pair<uint32_t, uint32_t>>{{0, kFlushed}, {1, kFlushed}},
            "flush must notify both old callbacks once and preserve the new packet");
    PacketCells(1, 0, kPacketPending, "flush overwrote the reused cells");
    callbacks.clear();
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

constexpr uint32_t kFilter = 832;
constexpr std::array<float, 12> kLeftImpulse{
    0.125000000f, 0.156250000f, 0.132812500f, 0.087890625f, 0.043457031f, 0.010375977f,
    -0.008758545f, -0.016136169f, -0.015790939f, -0.011670589f, -0.006692767f, -0.002530664f,
};
constexpr std::array<float, 12> kRightImpulse{
    0.031250000f, 0.052734375f, 0.065551758f, 0.071067810f, 0.070763111f, 0.066111892f,
    0.058491485f, 0.049120462f, 0.039022166f, 0.029009558f, 0.019687005f, 0.011464652f,
};

void FilterDescriptor(uint32_t mode) {
    W32(kFilter, mode);
    W32(kFilter + 4, 0);
    W32(kFilter + 8, uint32_t(-4096));
    W32(kFilter + 12, 32768);
    W32(kFilter + 16, uint32_t(-8192));
    W32(kFilter + 20, 32768);
}

void LowPassReference() {
    for (uint32_t i = 0; i < 160; ++i) W16(kSample + i * 2, i < 2 ? 16384 : 0);
    std::array<float, 70 * audio::kChannels> whole{};
    std::array<float, 70 * audio::kChannels> sliced{};
    for (bool split : {false, true}) {
        Voice& v = NewVoice(false);
        v.channels = 2;
        v.align = 4;
        v.bytes = v.play_len = v.loop_len = 320;
        FilterDescriptor(1);
        CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, v, {kVoice, kFilter});
        CallVoice<hle_args_IDirectSoundBuffer_PlayEx>(buf_PlayEx, v, {kVoice, 0, 0, 0});
        if (split) {
            Render(sliced.data(), 7);
            CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, v, {kVoice, 0});
            Render(sliced.data() + 7 * audio::kChannels, 31);
            CallVoice<hle_args_IDirectSoundBuffer_Pause>(buf_Pause, v, {kVoice, 1});
            CheckPcm(9, 0, 0);
            CallVoice<hle_args_IDirectSoundBuffer_Pause>(buf_Pause, v, {kVoice, 0});
            Render(sliced.data() + 38 * audio::kChannels, 32);
        } else {
            Render(whole.data(), 70);
            Require(whole[0] == kLeftImpulse[0] && whole[1] == kRightImpulse[0],
                    "stereo impulse must start with distinct upstream channel levels");
        }
        float frame[audio::kChannels]{};
        CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
        Render(frame, 1);
        CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
        CallVoice<hle_args_IDirectSoundBuffer_PlayEx>(buf_PlayEx, v, {kVoice, 0, 0, 2});
        Render(frame, 1);
        Require(frame[0] == kLeftImpulse[0] && frame[1] == kRightImpulse[0], "PlayEx must clear the previous filter history");
        CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
        CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
        CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
        Render(frame, 1);
        Require(frame[0] == kLeftImpulse[0] && frame[1] == kRightImpulse[0], "Play must clear the previous filter history");
        FilterDescriptor(0);
        CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, v, {kVoice, kFilter});
        CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
        Render(frame, 1);
        Require(frame[0] == 0.5f && frame[1] == 0.5f, "disabled filter must pass the sample through");
        FilterDescriptor(1);
        CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, v, {kVoice, kFilter});
        CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
        Render(frame, 1);
        Require(frame[0] == kLeftImpulse[0] && frame[1] == kRightImpulse[0], "disabling the filter must clear its history");
    }
    for (uint32_t i = 0; i < kLeftImpulse.size(); ++i) {
        Require(std::abs(whole[i * audio::kChannels] - kLeftImpulse[i]) < 0.000001f &&
                std::abs(whole[i * audio::kChannels + 1] - kRightImpulse[i]) < 0.000001f,
                "stereo impulse must match both upstream low-pass channels");
    }
    Require(whole == sliced, "partial rendering and pause must retain the channel filter histories");

    for (uint32_t i = 0; i < 64; ++i) W16(kSample + i * 2, 16384);
    Voice& voice = NewVoice(true);
    voice.max_packets = 2;
    FilterDescriptor(1);
    CallStream(GUEST(CDirectSoundStream_SetFilter), {kVoice, kFilter});
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0 && SubmitPacket(kVoice, 1, 31, 0) == 0,
            "filter fixture could not queue its stream packets");
    float frame[audio::kChannels]{};
    Render(frame, 1);
    Require(frame[0] == 0.125f, "stream impulse onset must use its own filter");
    PacketCells(0, 0, kPacketPending, "filter must not change packet delivery timing");
    Render(frame, 1);
    Require(frame[0] == 0.28125f, "the second packet must continue the filter history");
    CallStream(GUEST(CDirectSoundStream_Flush), {kVoice});
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0, "new stream packet after flush was refused");
    Render(frame, 1);
    Require(frame[0] == 0.125f, "the first packet after flush must reset its filter history");
    DoWork();
    PacketCells(0, 2, 0, "the filtered packet did not complete");

    W16(kSample + 2, 0);
    Voice& dry = NewVoice(false);
    dry.is3d = true;
    dry.mode = 2;
    FilterDescriptor(3);
    CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, dry, {kVoice, kFilter});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, dry, {kVoice, 0, 0, 0});
    Render(frame, 1);
    Require(frame[0] == 0.5f, "mode 3 on a 3D voice must leave its DLS2 low pass off");
    dry.is3d = false;
    FilterDescriptor(2);
    CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, dry, {kVoice, kFilter});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, dry, {kVoice, 0});
    Render(frame, 1);
    Require(frame[0] == 0.5f, "equalizer-only mode must leave the low pass off");
    FilterDescriptor(3);
    CallVoice<hle_args_IDirectSoundBuffer_SetFilter>(buf_SetFilter, dry, {kVoice, kFilter});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, dry, {kVoice, 0});
    Voice& other = g_voices[2];
    other.data = kSample;
    other.bytes = other.play_len = 4;
    other.playing = true;
    Render(frame, 1);
    Require(frame[0] == 0.625f, "a mono combined mode must filter only the selected voice");
    Render(frame, 1);
    Require(frame[0] == kLeftImpulse[1], "another voice must not share the selected voice's filter history");
}

void Format(uint16_t channels) {
    W16(kFormat, 1);
    W16(kFormat + 2, channels);
    W32(kFormat + 4, audio::kRate);
    W16(kFormat + 12, channels * 2);
    W16(kFormat + 14, 16);
}

Voice& RoutedVoice(bool stream, bool spatial, uint16_t channels, uint32_t bins, uint32_t extra_flags = 0) {
    constexpr uint32_t kDesc = 704;
    g_voices.clear();
    Format(channels);
    std::fill_n(guest + kDesc, 24, 0);
    W32(kDesc + (stream ? 0 : 4), (spatial ? 0x10u : 0u) | extra_flags);
    W32(kDesc + (stream ? 8 : 12), kFormat);
    W32(kDesc + (stream ? 20 : 16), bins);
    g_started = true;
    Require((stream ? NewStream(kDesc, kOutput) : NewBuffer(kDesc, kOutput)) == 0 && R32(kOutput) == kObject,
            "voice creation must return the allocated object");
    if (stream) {
        Require(kStreamVtable != 0 && kStreamVtable2 != 0 && kStreamVtable != kStreamVtable2 &&
                R32(kObject + XDK_CDirectSoundStream_Vtable) == kStreamVtable &&
                R32(kObject + XDK_CDirectSoundStream_Vtable2) == kStreamVtable2,
                "stream creation must install both voice tables");
    }
    g_started = false;
    return g_voices.at(kObject);
}

void ExpectBins(const Voice& v, std::initializer_list<uint32_t> bins) {
    constexpr uint32_t kProps = 896;
    WriteVoiceProps(v, kProps);
    Require(R32(kProps) == bins.size(), "unexpected number of default mix bins");
    uint32_t p = kProps + 4;
    for (uint32_t bin : bins) {
        Require(R32(p) == bin && R32(p + 4) == 0, "unexpected mix bin order or volume");
        p += 8;
    }
}

void DefaultBinsReference() {
    for (bool stream : {false, true}) {
        Voice& v = RoutedVoice(stream, true, 1, 0);
        ExpectBins(v, {6, 8, 7, 9, 10});
        auto format = stream ? GUEST(CDirectSoundStream_SetFormat) : GUEST(IDirectSoundBuffer_SetFormat);
        auto route = stream ? GUEST(CDirectSoundStream_SetMixBins) : GUEST(IDirectSoundBuffer_SetMixBins);
        Format(2);
        Require(CallStream(format, {kObject, kFormat}) == 0, "stereo format failed");
        ExpectBins(v, {0, 1});
        Format(1);
        Require(CallStream(format, {kObject, kFormat}) == 0, "mono format failed");
        ExpectBins(v, {6, 8, 7, 9, 10});

        W32(kPairs, 0);
        Require(CallStream(route, {kObject, kPairs}) == 0, "empty mix bin list failed");
        ExpectBins(v, {0, 1});
        W32(kPairs, 1);
        W32(kPairs + 4, kPairs + 8);
        W32(kPairs + 8, kCentre);
        W32(kPairs + 12, 0);
        Require(CallStream(route, {kObject, kPairs}) == 0, "explicit centre route failed");
        Format(2);
        CallStream(format, {kObject, kFormat});
        Format(1);
        CallStream(format, {kObject, kFormat});
        ExpectBins(v, {kCentre});
        W32(kPairs + 8, kCrosstalkFrontLeft);
        W32(kPairs + 12, uint32_t(-600));
        SetBinVolumes(v, kPairs);
        Require(CallStream(route, {kObject, 0}) == 0, "restoring default bins failed");
        ExpectBins(v, {6, 8, 7, 9, 10});
        ExpectBins(RoutedVoice(stream, true, 2, 0), {0, 1});
        ExpectBins(RoutedVoice(stream, false, 1, 0), {0, 1});
    }
}

void StartMono(bool stream, uint32_t frames, uint16_t sample = 16384) {
    for (uint32_t i = 0; i < frames; ++i) W16(kSample + i * 2, sample);
    if (stream) {
        Require(SubmitPacket(kObject, 0, frames, 0) == 0, "mono packet failed");
    } else {
        CallStream(GUEST(IDirectSoundBuffer_SetBufferData), {kObject, kSample, frames * 2});
        CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 0});
    }
}

void DefaultSpeakerReference() {
    for (bool stream : {false, true}) {
        Voice& v = RoutedVoice(stream, true, 1, 0);
        v.p[2] = 1;
        StartMono(stream, 1024);
        float out[480 * audio::kChannels];
        Render(out, 1);
        for (uint32_t mode : {2u, 0u}) {
            if (stream) v.mode = mode;
            else CallStream(GUEST(IDirectSoundBuffer_SetMode), {kObject, mode, 0});
            Render(out, 480);
            for (uint32_t i = 0; i < 480; ++i) {
                const float* frame = out + i * audio::kChannels;
                Require(frame[kFrontLeft] == 0.5f && frame[kFrontRight] == 0.5f,
                        "switching 3D must keep the front pair playing");
                Require(frame[kBackLeft] == 0 && frame[kBackRight] == 0,
                        "switching 3D must not duplicate the front pair");
            }
        }
        W16(kSample + 2, 8192);
        Format(2);
        if (stream) {
            CallStream(GUEST(CDirectSoundStream_SetFormat), {kObject, kFormat});
            Require(SubmitPacket(kObject, 0, 4, 0) == 0, "stereo packet failed");
        } else {
            CallStream(GUEST(IDirectSoundBuffer_SetFormat), {kObject, kFormat});
            CallStream(GUEST(IDirectSoundBuffer_SetCurrentPosition), {kObject, 0});
        }
        Render(out, 2);
        Require(out[kFrontLeft] == 0.5f && out[kFrontRight] == 0.25f,
                "a stereo format must play both channels from its first frame");
        if (stream) DoWork();
    }
}

void ChangeToSpeakers() {
    W32(kPairs, 2);
    W32(kPairs + 4, kPairs + 8);
    W32(kPairs + 8, kFrontLeft);
    W32(kPairs + 12, uint32_t(-600));
    W32(kPairs + 16, kFrontRight);
    W32(kPairs + 20, uint32_t(-900));
    for (bool stream : {false, true}) {
        Voice& v = RoutedVoice(stream, true, 1, 0);
        v.mode = 2;
        StartMono(stream, 481);
        float out[480 * audio::kChannels];
        Render(out, 1);
        Require(out[kFrontLeft] == 0.5f && out[kFrontRight] == 0.5f, "mono voice must start at full level");
        auto route = stream ? GUEST(CDirectSoundStream_SetMixBins) : GUEST(IDirectSoundBuffer_SetMixBins);
        Require(CallStream(route, {kObject, kPairs}) == 0, "explicit speaker route failed");
        Render(out, 480);
        for (uint32_t i = 0; i < 480; ++i) {
            const float* frame = out + i * audio::kChannels;
            float t = float(i + 1) / 480;
            Require(std::abs(frame[kFrontLeft] - std::lerp(0.5f, 0.25059362f, t)) < 0.00001f &&
                    std::abs(frame[kFrontRight] - std::lerp(0.5f, 0.1774067f, t)) < 0.00001f,
                    "switching to explicit speakers must preserve the whole ramp");
        }
        if (stream) DoWork();
    }
}

void EarHistoryReference() {
    for (bool stream : {false, true}) {
        RoutedVoice(stream, true, 1, 0).p[0] = 1;
        StartMono(stream, 64, 0);
        std::array<float, 64 * audio::kChannels> fresh;
        Render(fresh.data(), 64);
        if (stream) DoWork();
        for (bool reformat : {false, true}) {
            Voice& v = RoutedVoice(stream, true, 1, 0);
            v.p[0] = 1;
            StartMono(stream, 128);
            std::array<float, 64 * audio::kChannels> out;
            Render(out.data(), 64);
            Require(out[kFrontLeft] == 0 && out[kFrontRight] == 0.5f &&
                    out[63 * audio::kChannels + kFrontLeft] == 0.5f, "the far ear must contain delayed sound");
            FilterDescriptor(0);
            auto filter = stream ? GUEST(CDirectSoundStream_SetFilter) : GUEST(IDirectSoundBuffer_SetFilter);
            CallStream(filter, {kObject, kFilter});
            Render(out.data(), 1);
            Require(out[kFrontLeft] == 0.5f, "a low pass change must preserve the playing delay");
            if (reformat) {
                auto format = stream ? GUEST(CDirectSoundStream_SetFormat) : GUEST(IDirectSoundBuffer_SetFormat);
                Format(2);
                CallStream(format, {kObject, kFormat});
                Format(1);
                CallStream(format, {kObject, kFormat});
            } else if (stream) {
                CallStream(GUEST(CDirectSoundStream_Flush), {kObject});
            } else {
                CallStream(GUEST(IDirectSoundBuffer_Stop), {kObject});
            }
            if (stream || !reformat) {
                StartMono(stream, 64, 0);
            } else {
                std::fill_n(guest + kSample, 256, 0);
                CallStream(GUEST(IDirectSoundBuffer_SetCurrentPosition), {kObject, 0});
            }
            Render(out.data(), 64);
            Require(out == fresh, "a new sound must not replay the previous ear delay");
            if (stream) DoWork();
        }
    }
}

void DefaultRouteControls() {
    W32(kPairs, 5);
    W32(kPairs + 4, kPairs + 8);
    uint32_t p = kPairs + 8;
    for (uint32_t bin : {6, 8, 7, 9, 10}) {
        W32(p, bin);
        W32(p + 4, 0);
        p += 8;
    }
    for (bool stream : {false, true}) {
        Voice& v = RoutedVoice(stream, true, 1, kPairs);
        v.mode = 2;
        Gains explicit_levels = Levels(v, Locate(v));
        Require(explicit_levels.bin[kLeftEar][kFrontLeft] == 1 && explicit_levels.bin[kRightEar][kBackRight] == 1 &&
                explicit_levels.bin[kRightEar][kFrontRight] == 1 && explicit_levels.bin[kLeftEar][kBackLeft] == 1,
                "explicit crosstalk bins must keep their disabled route");
        SetBins(v, 0);
        effects_image_present = true;
        Gains image = Levels(v, Locate(v));
        Require(image.bin[kLeftEar][kCrosstalkFrontLeft] > 0 && image.bin[kRightEar][kCrosstalkBackRight] > 0 &&
                image.bin[0][kI3dl2] > 0, "the image must receive both ear pairs and the room send");
        effects_image_present = false;
        v.use_data = true;
        v.voice_data[kDataDirect] = uint32_t(-2000);
        Gains supplied = Levels(v, Locate(v));
        Require(std::abs(supplied.bin[kLeftEar][kFrontLeft] - 0.1f) < 0.000001f,
                "title levels take precedence over the default route");
    }
}

uint32_t Bits(float value) { return std::bit_cast<uint32_t>(value); }

constexpr uint32_t kSpatial = 896;

void BufferParameters(float z, float distance, float rolloff) {
    std::fill_n(guest + kSpatial, 0x4C, 0);
    W32(kSpatial, 0x4C);
    W32(kSpatial + 12, Bits(z));
    W32(kSpatial + 0x1C, 360);
    W32(kSpatial + 0x20, 360);
    W32(kSpatial + 0x2C, Bits(1));
    W32(kSpatial + 0x34, Bits(1));
    W32(kSpatial + 0x38, Bits(10));
    W32(kSpatial + 0x40, Bits(distance));
    W32(kSpatial + 0x44, Bits(rolloff));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
}

uint32_t DopplerCursor(Voice& voice, uint32_t frames) {
    CallStream(GUEST(IDirectSoundBuffer_SetCurrentPosition), {kObject, 0});
    std::array<float, 32 * audio::kChannels> samples{};
    Require(frames <= 32, "Doppler cursor fixture frame span");
    Render(samples.data(), frames);
    CallVoice<hle_args_IDirectSoundBuffer_GetCurrentPosition>(buf_GetCurrentPosition, voice, {kObject, kOutput, 0});
    return R32(kOutput);
}

void DopplerReference() {
    Voice& plain = RoutedVoice(false, false, 1, 0);
    StartMono(false, 256);
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 288000});
    Require(DopplerCursor(plain, 32) == 384, "nonspatial frequency must preserve the parent high rate");

    Voice& v = RoutedVoice(false, true, 1, 0);
    BufferParameters(2, 1, 1);
    W32(kSpatial + 0x48, Bits(1));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    CallStream(GUEST(IDirectSound_SetDistanceFactor), {0, Bits(1), 0});
    CallStream(GUEST(IDirectSound_SetDopplerFactor), {0, Bits(1), 0});
    CallStream(GUEST(IDirectSound_SetVelocity), {0, 0, 0, 0, 0});
    StartMono(false, 256);

    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(-171), 0});
    Require(DopplerCursor(v, 32) == 96, "approaching voice must advance 48 frames in 32");
    v.p[2] = 4;
    Require(DopplerCursor(v, 32) == 96, "radial velocity must normalize by distance");
    v.p[2] = 2;
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 144000});
    Require(DopplerCursor(v, 32) == 256, "Doppler-adjusted rate must stay within four times the mix rate");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, 0, 0});
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 180000});
    Require(DopplerCursor(v, 32) == 240, "stationary spatial rate below the pitch limit must stay unchanged");
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 300000});
    Require(DopplerCursor(v, 32) == 256, "stationary spatial rate must stay capped at factor one");
    for (float speed : {-0.01f, 0.01f}) {
        CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(speed), 0});
        Require(DopplerCursor(v, 32) == 256, "small radial motion must not change the capped rate");
    }
    v.p[2] = 0;
    Require(DopplerCursor(v, 32) == 256, "crossing the listener must not lift the pitch limit");
    v.p[2] = 2;
    v.mode = 2;
    Require(DopplerCursor(v, 32) == 400, "disabled 3D must retain the high base rate");
    v.mode = 0;
    v.use_data = true;
    Require(DopplerCursor(v, 32) == 400, "title-supplied voice data must retain the high base rate");
    v.use_data = false;
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 48000});
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(171), 0});
    Require(DopplerCursor(v, 32) == 32, "receding voice must advance 16 frames in 32");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(-1000), 0});
    Require(DopplerCursor(v, 32) == 128, "approaching pitch must clamp at twice the base rate");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(1000), 0});
    DopplerCursor(v, 32);
    Require(v.pos == 0.125, "receding pitch must clamp at one part in 256");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(NAN), 0});
    Require(DopplerCursor(v, 32) == 64, "nonfinite radial motion must preserve base pitch");

    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, 0, 0});
    CallStream(GUEST(IDirectSound_SetVelocity), {0, 0, 0, Bits(171), 0});
    Require(DopplerCursor(v, 32) == 96, "listener motion alone must change pitch");
    v.p[2] = 0;
    Require(DopplerCursor(v, 32) == 64, "coincident source and listener must preserve base pitch");
    v.p[2] = 2;
    v.mode = 1;
    Require(DopplerCursor(v, 32) == 64, "head-relative source must ignore listener velocity");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, Bits(-171), 0});
    Require(DopplerCursor(v, 32) == 96, "head-relative source must retain its own motion");
    v.mode = 2;
    Require(DopplerCursor(v, 32) == 64, "disabled 3D must preserve base pitch");
    v.mode = 0;
    v.use_data = true;
    v.voice_data[kDataPitch] = 4096;
    Require(DopplerCursor(v, 32) == 64, "title voice data pitch must stay separate");
    v.use_data = false;

    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, 0, 0});
    BufferParameters(2, 2, 1);
    W32(kSpatial + 0x18, Bits(-171));
    W32(kSpatial + 0x48, Bits(0.25f));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(DopplerCursor(v, 32) == 96, "buffer parameters must set velocity and Doppler factor");
    CallStream(GUEST(IDirectSoundBuffer_SetVelocity), {kObject, 0, 0, 0, 0});
    CallStream(GUEST(IDirectSound_SetVelocity), {0, 0, 0, 0, 0});
    std::fill_n(guest + kSpatial, 0x40, 0);
    W32(kSpatial, 0x40);
    W32(kSpatial + 0x18, Bits(171));
    W32(kSpatial + 0x24, Bits(1));
    W32(kSpatial + 0x2C, Bits(1));
    W32(kSpatial + 0x34, Bits(2));
    W32(kSpatial + 0x38, Bits(1));
    W32(kSpatial + 0x3C, Bits(0.5f));
    CallStream(GUEST(IDirectSound_SetAllParameters), {0, kSpatial, 0});
    Require(DopplerCursor(v, 32) == 80, "listener and voice distance and Doppler factors must combine");
    CallVoice<hle_args_IDirectSoundBuffer_SetDopplerFactor>(buf_SetDopplerFactor, v, {kObject, Bits(0), 0});
    Require(DopplerCursor(v, 32) == 64, "zero voice Doppler factor must preserve base pitch");
    CallVoice<hle_args_IDirectSoundBuffer_SetDopplerFactor>(buf_SetDopplerFactor, v, {kObject, Bits(0.25f), 0});
    CallStream(GUEST(IDirectSound_SetDopplerFactor), {0, Bits(NAN), 0});
    Require(DopplerCursor(v, 32) == 64, "nonfinite Doppler factor must preserve base pitch");
    CallStream(GUEST(IDirectSound_SetDopplerFactor), {0, 0, 0});
    Require(DopplerCursor(v, 32) == 64, "zero Doppler factor must preserve base pitch");

    Voice& stream = RoutedVoice(true, true, 1, 0);
    CallStream(GUEST(IDirectSound_SetDistanceFactor), {0, Bits(1), 0});
    CallStream(GUEST(IDirectSound_SetDopplerFactor), {0, Bits(1), 0});
    CallStream(GUEST(IDirectSound_SetVelocity), {0, 0, 0, 0, 0});
    CallStream(GUEST(CDirectSoundStream_SetPosition), {kObject, 0, 0, Bits(2), 0});
    CallStream(GUEST(CDirectSoundStream_SetVelocity), {kObject, 0, 0, Bits(-171), 0});
    StartMono(true, 48);
    std::array<float, 32 * audio::kChannels> samples{};
    Render(samples.data(), 31);
    DoWork();
    Require(stream.pos == 46.5, "stream Doppler must advance fractional source frames");
    PacketCells(0, 0, kPacketPending, "Doppler packet must remain pending before its final source frame");
    Render(samples.data(), 1);
    DoWork();
    PacketCells(0, 96, 0, "Doppler packet must complete on its measured frame");
}

void DistanceReference() {
    for (bool stream : {false, true}) {
        Voice& v = RoutedVoice(stream, true, 1, 0, 0x20000);
        if (stream) {
            CallStream(GUEST(CDirectSoundStream_SetPosition), {kObject, 0, 0, Bits(4), 0});
            CallStream(GUEST(CDirectSoundStream_SetMaxDistance), {kObject, Bits(10), 0});
            CallStream(GUEST(CDirectSoundStream_SetRolloffFactor), {kObject, Bits(3), 0});
        } else {
            BufferParameters(4, 1, 3);
        }
        Require(std::abs(Locate(v).att - 0.1f) < 1e-6f, "voice rolloff must scale distance beyond the minimum");
        CallStream(GUEST(IDirectSound_SetRolloffFactor), {0, Bits(0.5f), 0});
        StartMono(stream, 256);
        float out[32 * audio::kChannels]{};
        Render(out, 32);
        Require(std::abs(out[kFrontLeft] - 1.0f / 11) < 1e-6f && v.pos == 32,
                "listener and voice rolloff must combine without changing playback speed");
        CallStream(GUEST(IDirectSound_SetRolloffFactor), {0, 0, 0});
        Require(Locate(v).att == 1, "zero rolloff must keep full level");
        CallStream(GUEST(IDirectSound_SetRolloffFactor), {0, Bits(1), 0});
        v.p[2] = 10;
        Require(Locate(v).att == 0, "mute at maximum must include the boundary");
        v.p[2] = NAN;
        Require(Locate(v).att == 0, "an invalid position must not play at full level");
        v.curve = {0.5f};
        v.p[2] = 11;
        Require(Locate(v).att == 0, "mute at maximum must also apply to custom curves");
        v.p[2] = 5.5f;
        Require(Locate(v).att == 0.75f, "a custom curve replaces the rolloff factors");
        v.p[2] = NAN;
        Require(Locate(v).att == 0, "an invalid position must stay silent before curve lookup");
        v.p[2] = 4;
        v.max_dist = NAN;
        Require(Locate(v).att == 0, "an invalid curve extent must stay silent");
        v.mode = 2;
        Require(Locate(v).att == 1, "disabled 3D must bypass distance");
        v.mode = 0;
        v.use_data = true;
        v.voice_data[kDataDistance] = uint32_t(-2000);
        Require(std::abs(Locate(v).att - 0.1f) < 1e-6f, "title distance takes precedence");
    }
    Voice& b = RoutedVoice(false, true, 1, 0);
    BufferParameters(40, 1, 1);
    Require(std::abs(Locate(b).att - 0.1f) < 1e-6f, "without mute the level stops falling at the maximum");
    b.max_dist = 0.5f;
    Require(Locate(b).att == 1, "a maximum below the minimum must not amplify a voice");
    b.curve = {0.25f};
    Require(Locate(b).att == 1, "a reversed distance range must bypass the curve");
    b.max_dist = b.min_dist;
    Require(Locate(b).att == 1, "an empty distance range must bypass the curve");
    b.curve.clear();
    BufferParameters(-0.15f, 2, 1);
    surround = true;
    Require(Locate(b).front > 0 && Locate(b).back < 1, "a near voice must reach both pairs");
    CallStream(GUEST(IDirectSound_SetDistanceFactor), {0, Bits(2), 0});
    Require(Locate(b).front == 0 && Locate(b).back == 1, "both distance factors must scale the near zone");
    surround = false;
    std::fill_n(guest + kSpatial, 0x40, 0);
    W32(kSpatial, 0x40);
    W32(kSpatial + 0x24, Bits(1));
    W32(kSpatial + 0x2C, Bits(1));
    W32(kSpatial + 0x34, Bits(1));
    W32(kSpatial + 0x38, Bits(0.5f));
    CallStream(GUEST(IDirectSound_SetAllParameters), {0, kSpatial, 0});
    surround = true;
    Require(Locate(b).front > 0, "listener parameters must restore the near zone");
    surround = false;
    b.p[2] = 4;
    Require(Locate(b).att == 0.4f, "listener parameters must set rolloff");
    CallStream(GUEST(IDirectSound_SetRolloffFactor), {0, Bits(1), 0});
    Voice& plain = RoutedVoice(false, false, 1, 0, 0x20000);
    BufferParameters(40, 1, 3);
    Require(Locate(plain).att == 1, "distance flags must leave ordinary voices alone");
}

void ConeReference() {
    Voice& v = RoutedVoice(false, true, 1, 0);
    BufferParameters(1, 1, 1);
    W32(kSpatial + 0x1C, 90);
    W32(kSpatial + 0x20, 270);
    W32(kSpatial + 0x30, uint32_t(-2000));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(std::abs(Locate(v).att - 0.1f) < 1e-6f, "a cone facing away must use its outside level");
    W32(kSpatial + 0x2C, Bits(-1));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(Locate(v).att == 1, "a cone facing the listener must keep full level");
    W32(kSpatial + 0x2C, 0);
    W32(kSpatial + 0x24, Bits(1));
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(std::abs(Locate(v).att - 0.31622777f) < 1e-6f, "a sideways cone interpolates in millibels");
    W32(kSpatial + 0x20, 90);
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(Locate(v).att == 0, "equal cone angles use a one degree transition");
    W32(kSpatial + 0x30, INT32_MAX);
    CallStream(GUEST(IDirectSoundBuffer_SetAllParameters), {kObject, kSpatial, 0});
    Require(Locate(v).att == 1, "an invalid outside level must not amplify the buffer");
    Voice& s = RoutedVoice(true, true, 1, 0);
    CallStream(GUEST(CDirectSoundStream_SetPosition), {kObject, 0, 0, Bits(2), 0});
    CallStream(GUEST(CDirectSoundStream_SetConeAngles), {kObject, 90, 270, 0});
    CallStream(GUEST(CDirectSoundStream_SetConeOrientation), {kObject, Bits(1), 0, 0, 0});
    CallStream(GUEST(CDirectSoundStream_SetConeOutsideVolume), {kObject, uint32_t(-2000), 0});
    StartMono(true, 256);
    float out[32 * audio::kChannels]{};
    Render(out, 32);
    Require(std::abs(out[kFrontLeft] - 0.07905694f) < 1e-6f && s.pos == 32,
            "a stream must combine cone and distance without changing speed");
    CallStream(GUEST(CDirectSoundStream_SetMode), {kObject, 2, 0});
    Require(Locate(s).att == 1, "disabled 3D must bypass the stream cone");
    CallStream(GUEST(IDirectSound_SetPosition), {0, 0, 0, Bits(3), 0});
    CallStream(GUEST(CDirectSoundStream_SetMode), {kObject, 0, 0});
    CallStream(GUEST(CDirectSoundStream_SetConeOrientation), {kObject, 0, 0, Bits(1), 0});
    Require(Locate(s).att == 1, "a cone must follow the listener position");
    CallStream(GUEST(CDirectSoundStream_SetMode), {kObject, 1, 0});
    Require(std::abs(Locate(s).att - 0.05f) < 1e-6f, "a head relative cone must ignore listener translation");
    CallStream(GUEST(CDirectSoundStream_SetConeOutsideVolume), {kObject, INT32_MAX, 0});
    Require(Locate(s).att == 0.5f, "an invalid outside level must not amplify the stream");
    CallStream(GUEST(CDirectSoundStream_SetConeOutsideVolume), {kObject, uint32_t(-2000), 0});
    CallStream(GUEST(CDirectSoundStream_SetConeAngles), {kObject, 360, 360, 0});
    Require(Locate(s).att == 0.5f, "an open cone must leave only distance");
    CallStream(GUEST(IDirectSound_SetPosition), {0, 0, 0, 0, 0});
}

void I3dl2SourceReference() {
    constexpr uint32_t kDescriptor = 768;
    for (uint32_t i = 0; i < 12; ++i) W32(kDescriptor + i * 4, 0);
    W32(kDescriptor + 4, uint32_t(-600));
    W32(kDescriptor + 8, uint32_t(-1500));
    W16(kSample, 16384);
    W16(kSample + 2, 0);
    Voice& v = NewVoice(false);
    v.is3d = true;
    v.p[2] = 1;
    v.nbins = 2;
    v.bin[0] = kCrosstalkFrontLeft;
    v.bin[1] = kI3dl2;
    effects_image_present = true;
    g_bin_headroom[kCrosstalkFrontLeft] = 0;
    g_bin_headroom[kI3dl2] = 0;
    CallVoice<hle_args_IDirectSoundBuffer_SetI3DL2Source>(buf_SetI3DL2Source, v, {kVoice, kDescriptor, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    std::array<float, 2 * kBins> bins{};
    MixVoice(v, bins.data(), 1, 0, 2);
    MixVoice(v, bins.data() + kBins, 1, 1, 2);
    Require(std::abs(bins[kCrosstalkFrontLeft] - 0.154716492f) < 0.000001f &&
            std::abs(bins[kBins + kCrosstalkFrontLeft] - 0.106842108f) < 0.000001f,
            "I3DL2 direct impulse must filter the crosstalk bins across slices");
    Require(std::abs(bins[kI3dl2] - 0.0548171997f * 0.177827941f) < 0.000001f &&
            std::abs(bins[kBins + kI3dl2] - 0.0488073491f * 0.177827941f) < 0.000001f,
            "I3DL2 room impulse must use its own filter and send level");

    v.nbins = 5;
    v.bin[2] = kCrosstalkFrontRight;
    v.bin[3] = kCrosstalkBackLeft;
    v.bin[4] = kCentre;
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    bins.fill(0);
    MixVoice(v, bins.data(), 1, 0, 1);
    Require(std::abs(bins[kI3dl2] - 0.154716492f * 0.177827941f) < 0.000001f,
            "I3DL2 centre sharing must use the direct coefficient for the room send");
    v.nbins = 2;

    for (uint32_t i = 0; i < 12; ++i) W32(kDescriptor + i * 4, 0);
    W32(kDescriptor + 44, std::bit_cast<uint32_t>(10000.0f));
    CallStream(GUEST(IDirectSound_SetI3DL2Listener), {0, kDescriptor, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    bins.fill(0);
    MixVoice(v, bins.data(), 1, 0, 1);
    Require(std::abs(bins[kCrosstalkFrontLeft] - 0.249542236f) < 0.000001f &&
            std::abs(bins[kI3dl2] - 0.0985717773f * 0.177827941f) < 0.000001f,
            "I3DL2 replay must start both filters fresh at the new listener frequency");

    v.use_data = true;
    v.voice_data[kDataDirect] = uint32_t(-600);
    v.voice_data[kDataRoom] = uint32_t(-1500);
    v.voice_data[kDataDirectFilter] = 58351;
    v.voice_data[kDataRoomFilter] = 45257;
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    bins.fill(0);
    MixVoice(v, bins.data(), 1, 0, 1);
    Require(std::abs(bins[kCrosstalkFrontLeft] - 0.0548171997f * 0.501187234f) < 0.000001f &&
            std::abs(bins[kI3dl2] - 0.154716492f * 0.177827941f) < 0.000001f,
            "title-supplied voice data must drive I3DL2 levels and coefficients");

    v.use_data = false;
    W32(kDescriptor + 2 * 4, std::bit_cast<uint32_t>(1.0f));
    CallStream(GUEST(IDirectSound_SetI3DL2Listener), {0, kDescriptor, 0});
    for (uint32_t i = 0; i < 12; ++i) W32(kDescriptor + i * 4, 0);
    W32(kDescriptor + 4, uint32_t(-600));
    W32(kDescriptor + 8, uint32_t(-1500));
    W32(kDescriptor + 16, std::bit_cast<uint32_t>(1.0f));
    W32(kDescriptor + 20, uint32_t(-600));
    W32(kDescriptor + 24, std::bit_cast<uint32_t>(0.75f));
    W32(kDescriptor + 28, uint32_t(-600));
    W32(kDescriptor + 32, std::bit_cast<uint32_t>(0.25f));
    CallVoice<hle_args_IDirectSoundBuffer_SetI3DL2Source>(buf_SetI3DL2Source, v, {kVoice, kDescriptor, 0});
    v.p[2] = 2;
    CallVoice<hle_args_IDirectSoundBuffer_Stop>(buf_Stop, v, {kVoice});
    CallVoice<hle_args_IDirectSoundBuffer_SetCurrentPosition>(buf_SetCurrentPosition, v, {kVoice, 0});
    CallVoice<hle_args_IDirectSoundBuffer_Play>(buf_Play, v, {kVoice, 0, 0, 0});
    bins.fill(0);
    MixVoice(v, bins.data(), 1, 0, 1);
    Require(std::abs(bins[kCrosstalkFrontLeft] - 0.134986877f * 0.5f * 0.501187234f) < 0.000001f &&
            std::abs(bins[kI3dl2] - 0.0607833862f * 0.5f * std::pow(10.0f, -1048.0f / 2000)) < 0.000001f,
            "I3DL2 occlusion and obstruction must split loss and apply room rolloff");

    v.is3d = false;
    effects_image_present = false;
    v.channels = 2;
    v.align = 4;
    v.bin[0] = kFrontLeft;
    v.bin[1] = kFrontRight;
    v.pos = 0;
    v.has_gain = false;
    bins.fill(0);
    MixVoice(v, bins.data(), 1, 0, 1);
    Require(bins[kFrontLeft] == 0.5f && bins[kFrontRight] == 0,
            "I3DL2 parameters must leave nonspatial stereo dry");
}

void I3dl2StreamRestartReference() {
    effects_image_present = true;
    Voice& v = NewVoice(true);
    v.is3d = true;
    v.use_data = true;
    v.nbins = 2;
    v.bin[0] = kCrosstalkFrontLeft;
    v.bin[1] = kI3dl2;
    v.voice_data[kDataDirectFilter] = 45257;
    v.voice_data[kDataRoomFilter] = 58351;
    W16(kSample, 16384);
    FilterDescriptor(1);
    CallStream(GUEST(CDirectSoundStream_SetFilter), {kVoice, kFilter});
    Require(SubmitPacket(kVoice, 0, 1, 0) == 0, "could not queue the first I3DL2 stream packet");
    CallStream(GUEST(CDirectSoundStream_Discontinuity), {kVoice});
    std::array<float, kBins> first{};
    MixVoice(v, first.data(), 1, 0, 1);
    Require(std::abs(first[kCrosstalkFrontLeft] - 0.154716492f * 0.25f) < 0.000001f &&
            std::abs(first[kI3dl2] - 0.0548171997f * 0.25f) < 0.000001f,
            "I3DL2 stream must establish distinct histories after low-pass filtering");
    Require(!v.active, "drained discontinuous I3DL2 stream must deactivate");
    DoWork();
    PacketCells(0, 2, 0, "first I3DL2 stream packet must complete");

    Require(SubmitPacket(kVoice, 1, 1, 0) == 0, "could not reactivate the I3DL2 stream");
    std::array<float, kBins> resumed{};
    MixVoice(v, resumed.data(), 1, 0, 1);
    Require(resumed[kCrosstalkFrontLeft] == first[kCrosstalkFrontLeft],
            "I3DL2 stream reactivation must clear direct history");
    Require(resumed[kI3dl2] == first[kI3dl2], "I3DL2 stream reactivation must clear room history");
    DoWork();
    PacketCells(1, 2, 0, "reactivated I3DL2 stream packet must complete");
    effects_image_present = false;
}

}

uint8_t* kernel::g_base = guest;
const xbe::Image* kernel::g_image = nullptr;
kernel::ObjectRef kernel::FromHandle(uint32_t handle) {
    Require(handle == kEventHandle, "unexpected event handle");
    return event;
}
int32_t kernel::SetEvent(Object& object) {
    Require(&object == event.get(), "unexpected event object");
    ++events;
    return 0;
}
void kernel::StartHostThread(const char*, std::function<void(X86Context&)>) { std::abort(); }
uint32_t kernel::CallGuest(X86Context&, uint32_t address, const uint32_t* args, size_t count) {
    Require(address == kCallback && count == 3, "unexpected callback");
    uint32_t slot = args[1], status = args[2];
    Require(slot < 4, "unexpected callback packet");
    if (reuse_flushed_cells && slot == 1) {
        PacketCells(1, 0, kPacketPending, "later flush callback clobbered a newly submitted packet");
    } else {
        PacketCells(slot, slot == 3 ? 8 : 2, status, "callback must see the published packet first");
    }
    callbacks.emplace_back(slot, status);
    if (reuse_flushed_cells && slot == 0) {
        PacketCells(1, 2, kFlushed, "flush exposed a callback before publishing all withdrawn packets");
        Require(SubmitPacket(kVoice, 1, 10, 1) == 0, "first flush callback could not reuse the second packet cells");
    }
    if (reenter && slot == 0) {
        Require(CallStream(GUEST(CDirectSoundStream_Flush), {2}) == 0, "reentrant flush failed");
        Require(CallStream(GUEST(CDirectSoundStream_Release), {kVoice}) == 0, "reentrant release failed");
    }
    return 0;
}
std::string kernel::ReadCString(uint32_t, size_t) { std::abort(); }
bool kernel::ReadGameFile(const std::string&, std::vector<uint8_t>&) { std::abort(); }
X86Func* dispatch::Find(uint32_t) { std::abort(); }
uint32_t mem::AllocSystem(uint32_t size, uint32_t) {
    Require(g_started && g_voices.empty() && (size == 0x40 || size == 0x80), "unexpected voice allocation");
    return kObject;
}
void mem::FreeSystem(uint32_t object) {
    Require(object == kVoice, "unexpected released voice");
    ++released;
}
uint32_t mem::AllocContiguous(uint32_t, uint32_t, uint32_t, uint32_t) { std::abort(); }
void mem::FreeContiguous(uint32_t) { std::abort(); }
void logx::Write(Level, const char* format, ...) {
    Require(std::strcmp(format, "dsound: SetFilter's equalizer is not played") == 0, "unexpected mixer diagnostic");
}
void logx::Flush() { std::abort(); }
void audio::StartOutput(std::function<void(float*, uint32_t)>) { std::abort(); }
bool audio::IsMono() { return false; }
bool audio::IsSurround() { return surround; }
bool dsp::Loaded() { return effects_image_present; }
void dsp::Run(float*, uint32_t) { std::abort(); }
void dsp::SetListener(const float* listener) {
    Require(effects_image_present && listener[11] == 10000.0f, "unexpected mixer listener update");
}
void dsp::Load(const std::vector<uint8_t>&, size_t, const std::vector<uint32_t>&, int) { std::abort(); }

void HrtfTableReference() {
    using dsound::HrtfTables;
    std::vector<uint8_t> full(HrtfTables::kFullBytes);
    std::vector<uint8_t> light(HrtfTables::kLightBytes);
    auto index = [&](int azimuth, int elevation, uint16_t row) {
        size_t offset = HrtfTables::kRowsBytes + 2 * (azimuth / 3 * 31 + (elevation + 90) / 6);
        full[offset] = uint8_t(row);
        full[offset + 1] = uint8_t(row >> 8);
    };
    index(36, 36, 257);
    index(36, -36, 30);
    index(108, 36, 31);
    index(72, 36, 32);
    index(0, 90, 40);
    index(0, 0, 20);
    index(12, 72, 56);
    index(6, 72, 57);
    index(3, 0, 2221);
    const HrtfTables tables(full, light);
    Require(tables.Pair(35, 35, false, false) == full.data() + 257 * HrtfTables::kRowBytes &&
            tables.Pair(35, -35, false, false) == full.data() + 30 * HrtfTables::kRowBytes,
            "HRTF full lookup must use signed elevation and a little-endian row index");
    Require(tables.Pair(110, 35, false, false) == full.data() + 31 * HrtfTables::kRowBytes &&
            tables.Pair(110, 35, false, true) == full.data() + 32 * HrtfTables::kRowBytes,
            "HRTF surround lookup must fold rear azimuth to the front");
    Require(tables.Pair(141, 89, false, false) == full.data() + 40 * HrtfTables::kRowBytes,
            "HRTF lookup at a pole must ignore azimuth");
    Require(tables.Pair(6, 72, false, false) == full.data() + 56 * HrtfTables::kRowBytes,
            "HRTF high elevation must quantize azimuth in twelve-degree steps");
    Require(tables.Pair(NAN, 0, false, false) == full.data() + 20 * HrtfTables::kRowBytes &&
            tables.Pair(-1, 0, false, false) == full.data() + 20 * HrtfTables::kRowBytes,
            "HRTF invalid angles must use the straight-ahead pair");
    Require(tables.Pair(-90, 0, false, false) == full.data() + 20 * HrtfTables::kRowBytes,
            "HRTF negative side must use the straight-ahead pair before indexing");
    Require(tables.Pair(3, 0, false, false) == nullptr, "HRTF full lookup must reject a truncated ear pair");
    Require(tables.Pair(121, 80, true, true) == full.data() + HrtfTables::kLightOffset + 40 * HrtfTables::kPairBytes,
            "HRTF light mode must select the embedded light pair");
    const HrtfTables light_only({}, light);
    Require(light_only.Pair(121, 80, false, false) == light.data() + 20 * HrtfTables::kPairBytes,
            "HRTF full mode must fall back to the light-only table");
    Require(HrtfTables(std::span(full).first(full.size() - 1)).Pair(0, 0, false, false) == nullptr &&
            HrtfTables::Find(light).Pair(0, 0, false, false) == nullptr,
            "HRTF lookup must reject truncated and unrecognized data");
}

void HrtfEarReference() {
    using dsound::EarFilter;
    std::array<uint8_t, dsound::HrtfTables::kRowBytes> row{};
    std::array<float, EarFilter::kReach> samples{};
    float* latest = &samples.back();
    *latest = 0.5f;
    Require(EarFilter(nullptr).Run(latest) == 0.5f, "HRTF null row must pass the newest sample");
    row[0] = 0x70;
    row[1] = 0x90;
    row[30] = 0x0F;
    row[31] = 255;
    EarFilter filter(row.data());
    latest[-32] = 1;
    Require(filter.Run(latest) == 0.5f, "HRTF delay must clamp at 32 samples");
    latest[-32] = 0;
    latest[-33] = 1;
    Require(filter.Run(latest) == -0.0078125f, "HRTF tap must decode sign and exponent");
    latest[-33] = 0;
    latest[-62] = 1;
    Require(filter.Run(latest) == 0.00732421875f, "HRTF oldest tap must decode the exponent-zero mantissa");

    row.fill(0x70);
    row[31] = 0;
    samples.fill(0);
    samples[36] = 33554432;
    samples[37] = 2;
    samples[40] = -33554432;
    Require(EarFilter(row.data()).Run(latest) == 1, "HRTF accumulation must preserve x86 four-lane order");
    for (int k = 0; k < 31; k++) row[k] = uint8_t((37 * k + 11) % 256);
    row[31] = 5;
    for (int n = 0; n < int(samples.size()); n++) samples[n] = float((n * 7919) % 2003 - 1001) / 1000.0f;
    Require(std::bit_cast<uint32_t>(EarFilter(row.data()).Run(latest)) == 0x3D15DD40,
            "HRTF multiply and add must retain the x86 rounding");
}

void HrtfMixerReference() {
    using dsound::HrtfTables;
    std::vector<uint8_t> full(HrtfTables::kFullBytes);
    uint8_t* embedded_light = full.data() + HrtfTables::kLightOffset;
    uint8_t* side_pair = embedded_light + 30 * HrtfTables::kPairBytes;
    side_pair[0] = 0x70;
    side_pair[HrtfTables::kRowBytes] = 0x60;
    uint8_t* front_pair = embedded_light + 60 * HrtfTables::kPairBytes;
    front_pair[0] = front_pair[HrtfTables::kRowBytes] = 0x70;
    full[HrtfTables::kRowsBytes + 2 * (30 * 31 + 15)] = 4;
    full[4 * HrtfTables::kRowBytes] = 0x50;
    full[5 * HrtfTables::kRowBytes] = 0x70;
    full[HrtfTables::kRowsBytes + 2 * (20 * 31 + 21)] = 6;
    full[HrtfTables::kRowsBytes + 2 * (40 * 31 + 21)] = 8;
    full[HrtfTables::kRowsBytes + 2 * (20 * 31 + 15)] = 10;
    full[6 * HrtfTables::kRowBytes] = 0x60;
    full[7 * HrtfTables::kRowBytes] = 0x70;
    full[8 * HrtfTables::kRowBytes] = 0x40;
    full[9 * HrtfTables::kRowBytes] = 0x50;
    full[10 * HrtfTables::kRowBytes] = 0x70;
    full[11 * HrtfTables::kRowBytes] = 0x60;
    auto saved_tables = g_hrtf;
    bool saved_light = g_light_hrtf;
    g_hrtf = HrtfTables(full);
    g_light_hrtf = true;

    Voice& moving = RoutedVoice(false, true, 1, 0);
    moving.p[0] = 1;
    StartMono(false, 1024);
    std::array<float, audio::kChannels> frame{};
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.25f && frame[kFrontRight] == 0.125f,
            "HRTF right-side source must route far and near ears once each");
    moving.p[0] = -1;
    std::array<float, 480 * audio::kChannels> ramp{};
    Render(ramp.data(), 480);
    for (uint32_t i = 0; i < 480; i++) {
        float part = float(i) / 480;
        Require(std::abs(ramp[i * audio::kChannels + kFrontLeft] - (0.25f - 0.125f * part)) < 0.000001f &&
                std::abs(ramp[i * audio::kChannels + kFrontRight] - (0.125f + 0.125f * part)) < 0.000001f,
                "HRTF ear fade must follow the full block offset across slices");
    }
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.125f && frame[kFrontRight] == 0.25f,
            "HRTF left-side source must swap the near and far rows");
    moving.mode = 2;
    Render(ramp.data(), 480);
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.25f && frame[kFrontRight] == 0.25f,
            "HRTF disabled 3D must use the straight-ahead pair");

    CallStream(GUEST(DirectSoundUseFullHRTF), {});
    Voice& voice_data = RoutedVoice(false, true, 1, 0);
    voice_data.p[0] = -1;
    voice_data.use_data = true;
    voice_data.voice_data[kDataAzimuth] = Bits(90);
    StartMono(false, 128);
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.0625f && frame[kFrontRight] == 0.25f,
            "HRTF full mode must use the title-supplied direction");

    surround = true;
    Voice& elevated = RoutedVoice(false, true, 1, 0);
    elevated.use_data = true;
    elevated.voice_data[kDataAzimuth] = Bits(120);
    elevated.voice_data[kDataElevation] = Bits(36);
    StartMono(false, 128);
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.125f && frame[kFrontRight] == 0.25f,
            "HRTF mixed rear source must use both elevation and surround folding");
    surround = false;

    g_light_hrtf = true;
    front_pair[31] = front_pair[HrtfTables::kRowBytes + 31] = 1;
    Voice& restart = RoutedVoice(false, true, 1, 0);
    restart.p[2] = 1;
    StartMono(false, 128, 0);
    W16(kSample + 63 * 2, 16384);
    Render(ramp.data(), 64);
    CallStream(GUEST(IDirectSoundBuffer_SetCurrentPosition), {kObject, 0});
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0.25f && frame[kFrontRight] == 0.25f,
            "HRTF delayed impulse must survive a full history ring");
    Render(ramp.data(), 63);
    CallStream(GUEST(IDirectSoundBuffer_Stop), {kObject});
    CallStream(GUEST(IDirectSoundBuffer_SetCurrentPosition), {kObject, 0});
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 0});
    Render(frame.data(), 1);
    Require(frame[kFrontLeft] == 0 && frame[kFrontRight] == 0, "HRTF restart must clear prior ear samples");
    g_hrtf = saved_tables;
    g_light_hrtf = saved_light;
}

constexpr uint32_t kEnvelope = 800;

void SetBufferEnvelope(uint32_t mode, uint32_t release = 1, uint32_t type = 1) {
    const std::array<uint32_t, 8> config{type, mode, 1, 1, 1, 1, release, 128};
    for (uint32_t i = 0; i < config.size(); i++) W32(kEnvelope + 4 * i, config[i]);
    CallStream(GUEST(IDirectSoundBuffer_SetEG), {kObject, kEnvelope});
}

void BufferEnvelopeReference() {
    RoutedVoice(false, false, 1, 0).headroom = 1;
    SetBufferEnvelope(1);
    StartMono(false, 1200);
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 1});
    std::array<float, 1665 * audio::kChannels> samples{};
    Render(samples.data(), 1665);
    Require(samples[0] == 0 && samples[576 * audio::kChannels] == 0.03125f && samples[1056 * audio::kChannels] == 0.5f,
            "buffer volume envelope must follow the measured delay and attack");
    Require(samples[1600 * audio::kChannels] == 0.5f &&
            std::abs(samples[1632 * audio::kChannels] - 0.303265333f) < 1e-6f &&
            std::abs(samples[1664 * audio::kChannels] - 0.250980392f) < 1e-6f,
            "buffer volume envelope must cross from hold through decay to sustain");

    Voice& stereo = RoutedVoice(false, false, 2, 0);
    stereo.headroom = 1;
    SetBufferEnvelope(1);
    for (uint32_t i = 0; i < 600; i++) {
        W16(kSample + i * 4, 16384);
        W16(kSample + i * 4 + 2, 8192);
    }
    CallStream(GUEST(IDirectSoundBuffer_SetBufferData), {kObject, kSample, 600 * 4});
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 0});
    CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 24000});
    std::array<float, 1057 * audio::kChannels> split{};
    Render(split.data(), 7);
    Render(split.data() + 7 * audio::kChannels, 513);
    Render(split.data() + 520 * audio::kChannels, 537);
    for (uint32_t i = 0; i < 1057; i++) {
        Require(split[i * audio::kChannels] == samples[i * audio::kChannels] &&
                split[i * audio::kChannels + 1] == 0.5f * samples[i * audio::kChannels],
                "buffer envelope must scale every lane per output frame across render slices");
    }
    Require(stereo.pos == 528.5, "buffer envelope must not change source-frame advancement");

    RoutedVoice(false, false, 1, 0).headroom = 1;
    SetBufferEnvelope(2);
    StartMono(false, 128);
    Render(samples.data(), 40);
    Require(samples[32 * audio::kChannels] == 0.03125f, "attack mode must start without delay");
    CallStream(GUEST(IDirectSoundBuffer_Stop), {kObject});
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 2});
    Render(samples.data(), 33);
    Require(samples[16 * audio::kChannels] == 0.015625f && samples[32 * audio::kChannels] == 0.03125f,
            "starting a stopped buffer must reset its partial envelope frame");

    RoutedVoice(false, false, 1, 0).headroom = 1;
    SetBufferEnvelope(3);
    StartMono(false, 600);
    Render(samples.data(), 577);
    Require(samples[0] == 0.5f && std::abs(samples[576 * audio::kChannels] - 0.303265333f) < 1e-6f,
            "hold mode must start at full level and progress to decay");

    for (auto play : {GUEST(IDirectSoundBuffer_Play), GUEST(IDirectSoundBuffer_PlayEx)}) {
        Voice& v = RoutedVoice(false, false, 1, 0);
        v.headroom = 1;
        SetBufferEnvelope(1);
        StartMono(false, 64);
        Render(samples.data(), 65);
        Require(!v.playing && v.pos == 0, "natural end must reset the buffer cursor during an envelope");
        CallStream(play, {kObject, 0, 0, 5});
        Render(samples.data(), 32);
        Require(v.sync && v.pos == 0 && samples[0] == 0, "held buffer start must not advance its envelope or cursor");
        CallStream(GUEST(IDirectSound_SynchPlayback), {0});
        Render(samples.data(), 577);
        Require(samples[576 * audio::kChannels] == 0.03125f,
                play == GUEST(IDirectSoundBuffer_Play) ? "regular Play must start a new volume envelope"
                                                      : "PlayEx must start a new volume envelope");
    }

    RoutedVoice(false, false, 1, 0).headroom = 1;
    SetBufferEnvelope(1, 1, 0);
    StartMono(false, 64);
    Render(samples.data(), 1);
    Require(samples[0] == 0.5f, "pitch and filter descriptor must not change buffer volume");

    RoutedVoice(true, false, 1, 0).headroom = 1;
    W32(kEnvelope, 1);
    CallStream(GUEST(IDirectSoundStream_SetEG), {kObject, kEnvelope});
    StartMono(true, 1);
    Render(samples.data(), 1);
    DoWork();
    Require(samples[0] == 0.5f, "buffer envelopes must not change stream output");
    PacketCells(0, 2, 0, "buffer envelopes must not change stream completion");
}

void BufferReleaseReference() {
    auto sample_at = [](const auto& samples, uint32_t frame) { return samples[frame * audio::kChannels]; };
    std::array<float, 481 * audio::kChannels> out{};
    Voice& full = RoutedVoice(false, false, 1, 0);
    full.headroom = 1;
    SetBufferEnvelope(0);
    StartMono(false, 1024);
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 1});
    Render(out.data(), 32);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 1});
    Require(full.playing && full.looping, "StopEx release must keep the active buffer and loop");
    Render(out.data(), 64);
    CallStream(GUEST(IDirectSoundBuffer_Pause), {kObject, 1});
    std::array<float, 37 * audio::kChannels> paused{};
    Render(paused.data(), 37);
    Require(full.pos == 96 && std::all_of(paused.begin(), paused.end(), [](float x) { return x == 0; }),
            "paused release must preserve the buffer cursor and envelope clock");
    CallStream(GUEST(IDirectSoundBuffer_Pause), {kObject, 0});
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 1});
    Render(out.data() + 64 * audio::kChannels, 32);
    Require(std::abs(sample_at(out, 64) - 0.303265333f) < 1e-6f,
            "regular Play on a fading buffer must not restart its envelope");
    CallStream(GUEST(IDirectSoundBuffer_PlayEx), {kObject, 0, 0, 1});
    Render(out.data() + 96 * audio::kChannels, 384);
    Require(std::abs(sample_at(out, 96) - 0.183939725f) < 1e-6f,
            "PlayEx on a fading buffer must not restart its envelope");
    Require(sample_at(out, 32) == 0.5f && std::abs(sample_at(out, 384) - 0.00252673007f) < 1e-6f &&
            full.playing && full.pos == 512, "buffer release must follow the measured curve through sample 479");
    Render(out.data() + 480 * audio::kChannels, 1);
    Require(sample_at(out, 480) == 0 && !full.playing && full.pos == 0, "buffer release must end at sample 480");

    Voice& attack = RoutedVoice(false, false, 1, 0);
    attack.headroom = 1;
    SetBufferEnvelope(1);
    StartMono(false, 1200);
    std::array<float, 577 * audio::kChannels> before{};
    Render(before.data(), 577);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 1});
    Render(out.data(), 97);
    Require(sample_at(out, 0) == 0.0322265625f && sample_at(out, 31) == 0.0625f &&
            std::abs(sample_at(out, 96) - 0.0374420509f) < 1e-6f,
            "release during attack must keep the measured level and frame phase");

    Voice& repeated = RoutedVoice(false, false, 1, 0);
    repeated.headroom = 1;
    SetBufferEnvelope(0);
    StartMono(false, 1024);
    Render(out.data(), 32);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 1});
    Render(out.data(), 128);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 1});
    Render(out.data(), 481);
    Require(std::abs(sample_at(out, 0) - 0.1115650835f) < 1e-6f &&
            std::abs(sample_at(out, 32) - 0.1115650835f) < 1e-6f && sample_at(out, 480) == 0 &&
            !repeated.playing && repeated.pos == 0, "repeated release must restart from the fading level");

    Voice& live = RoutedVoice(false, false, 1, 0);
    live.headroom = 1;
    SetBufferEnvelope(0, 0);
    StartMono(false, 128);
    Render(out.data(), 32);
    SetBufferEnvelope(0, 1);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 1});
    Require(live.playing, "volume SetEG while playing must configure the next release");
    Render(out.data(), 65);
    Require(std::abs(sample_at(out, 64) - 0.303265333f) < 1e-6f,
            "live volume SetEG must configure the release curve");

    Voice& loop = RoutedVoice(false, false, 1, 0);
    loop.headroom = 1;
    SetBufferEnvelope(0);
    StartMono(false, 128);
    CallStream(GUEST(IDirectSoundBuffer_SetLoopRegion), {kObject, 0, 64});
    CallStream(GUEST(IDirectSoundBuffer_Play), {kObject, 0, 0, 1});
    Render(out.data(), 16);
    CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, 3});
    Require(loop.playing && !loop.looping, "StopEx release-and-leave must leave the loop without stopping immediately");
    Render(out.data(), 113);
    Require(!loop.playing && loop.pos == 0, "leaving a loop may reach its natural end before the release");

    for (uint32_t scenario = 0; scenario < 4; scenario++) {
        Voice& immediate = RoutedVoice(false, false, 1, 0);
        immediate.headroom = 1;
        if (scenario != 0) SetBufferEnvelope(0, scenario == 1 ? 0 : 1);
        StartMono(false, 64);
        CallStream(GUEST(IDirectSoundBuffer_SetFrequency), {kObject, 24000});
        Render(out.data(), 3);
        if (scenario == 3) CallStream(GUEST(IDirectSoundBuffer_Stop), {kObject});
        else CallStream(GUEST(IDirectSoundBuffer_StopEx), {kObject, 0, 0, scenario == 2 ? 0u : 1u});
        Require(!immediate.playing && immediate.pos == 1, "immediate buffer stops must preserve the whole-sample cursor");
    }
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "envelope") {
        BufferEnvelopeReference();
        BufferReleaseReference();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "hrtf") {
        HrtfTableReference();
        HrtfEarReference();
        HrtfMixerReference();
        return 0;
    }
    Require(argc == 1, "unknown mixer case");
    for (uint32_t i = 0; i < 128; ++i) W16(kSample + i * 2, uint16_t((i + 1) * 256));
    BufferReference();
    PacketCapacityReference();
    CallbackReference();
    callbacks.clear();
    FallbackReuseReference();
    FlushReuseReference();
    StreamReference();
    GainRampReference();
    LowPassReference();
    I3dl2SourceReference();
    I3dl2StreamRestartReference();
    DopplerReference();
    HrtfTableReference();
    HrtfEarReference();
    DefaultBinsReference();
    DefaultSpeakerReference();
    ChangeToSpeakers();
    EarHistoryReference();
    DefaultRouteControls();
    HrtfMixerReference();
    DistanceReference();
    ConeReference();
    BufferEnvelopeReference();
    BufferReleaseReference();
    std::puts("synthetic PCM and packet reference passed");
}
