#include <SDL3/SDL.h>

#include <atomic>
#include <cstring>

namespace {

SDL_AudioStreamCallback render_callback;
std::atomic<bool> opened_dummy{false};
std::atomic<bool> opened_device{false};
thread_local bool in_callback = false;

void SDLCALL ObservePull(void* userdata, SDL_AudioStream* stream, int additional, int total) {
    in_callback = true;
    render_callback(userdata, stream, additional, total);
    in_callback = false;
}

SDL_AudioStream* OpenObserved(SDL_AudioDeviceID device, const SDL_AudioSpec* spec,
                             SDL_AudioStreamCallback callback, void* userdata) {
    render_callback = callback;
    auto* stream = SDL_OpenAudioDeviceStream(device, spec, ObservePull, userdata);
    if (stream) {
        opened_device = true;
        opened_dummy = std::strcmp(SDL_GetCurrentAudioDriver(), "dummy") == 0;
    }
    return stream;
}

}

bool OpenedDummy() { return opened_dummy; }
bool OpenedDevice() { return opened_device; }
bool InDeviceCallback() { return in_callback; }

#define SDL_OpenAudioDeviceStream OpenObserved
#include "../../runtime/audio/sdl_audio.cpp"
