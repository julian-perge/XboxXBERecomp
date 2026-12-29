#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>

#include <SDL3/SDL.h>
#endif

#include "app/app.h"
#include "bridge/bridge.h"
#include "core/diag.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/d3d8.h"

namespace app {

namespace {

const auto g_start = std::chrono::steady_clock::now();

std::string Status() {
#ifdef _WIN32
    int pid = _getpid();
    const char* cursor = "null";
#else
    int pid = getpid();
    // SDL documents this call for the main thread only, but it only reads one flag, see
    // https://github.com/libsdl-org/SDL/blob/release-3.4.16/src/events/SDL_mouse.c#L1951.
    const char* cursor = !SDL_WasInit(SDL_INIT_VIDEO) ? "null" : SDL_CursorVisible() ? "true" : "false";
#endif
    double uptime = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    char numbers[96];
    std::snprintf(numbers, sizeof(numbers), ",\"pid\":%d,\"uptime_s\":%.3f,\"frames\":%u", pid, uptime,
                  d3d::Presents());
    return "{\"game\":" + bridge::JsonString(kGame.log) + numbers +
           ",\"renderer\":" + bridge::JsonString(RendererName(gpu::Renderer(Get().renderer))) +
           ",\"cursor\":" + cursor +
           ",\"log\":" + bridge::JsonString(logx::Path()) + "}";
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    return kernel::g_base && mem::Read(address, size, out);
}

void SetPad(const bridge::PadState& pad) {
    input::Pad p;
    if (pad.held) {
        p.buttons = pad.buttons;
        std::memcpy(p.analog, pad.analog, sizeof(p.analog));
        p.lx = pad.lx;
        p.ly = pad.ly;
        p.rx = pad.rx;
        p.ry = pad.ry;
    }
    input::SetBridgePad(p);
}

}  // namespace

void StartBridge() {
    if (!diag::Bridge()) return;
    bridge::Config config = {kGame.log, Status, ReadGuest, nullptr, SetPad};
    if (bridge::Start(config)) LOGR("bridge: listening for tools/xbe-drive.py");
    else LOGE("bridge: could not start");
}

}  // namespace app
