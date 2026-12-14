#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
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
#else
    int pid = getpid();
#endif
    double uptime = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    char numbers[96];
    std::snprintf(numbers, sizeof(numbers), ",\"pid\":%d,\"uptime_s\":%.3f,\"frames\":%u", pid, uptime,
                  d3d::Presents());
    return "{\"game\":" + bridge::JsonString(kGame.log) + numbers +
           ",\"renderer\":" + bridge::JsonString(RendererName(gpu::Renderer(Get().renderer))) +
           ",\"log\":" + bridge::JsonString(logx::Path()) + "}";
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    if (!kernel::g_base) return false;
    for (uint64_t page = address & ~(mem::kPage - 1); page < uint64_t(address) + size; page += mem::kPage)
        if (!mem::IsCommitted(uint32_t(page))) return false;
    std::memcpy(out, kernel::HostPtr(address), size);
    return true;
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
