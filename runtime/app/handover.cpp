// A title may relaunch itself between the front end and a level (a quick reboot on the Xbox, a new process here).
// The old instance keeps its window up in kernel::Relaunch until this one has presented its first frames, so the
// kept picture stays on screen through the switch. Here the window is created hidden and opens at that point.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>
#endif

#include <atomic>

#include "app/app.h"
#ifndef _WIN32
#include "core/host.h"
#endif
#include "core/log.h"
#include "kernel/kernel.h"

namespace app {

namespace {
#ifdef _WIN32
HANDLE g_ready = nullptr;
#else
// The named event is a local socket here: the old instance listens at the event's name before it starts this one, and
// waits for one byte from it.
int g_ready = -1;
#endif
std::atomic<bool> g_handing{false};
}  // namespace

bool StartHandover() {
#ifdef _WIN32
    g_ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, kernel::HandoverEvent(GetCurrentProcessId()).c_str());
    g_handing = g_ready != nullptr;
#else
    // HandoverAddress in kernel/boot.cpp builds the same address.
    std::string name = host::Utf8(kernel::HandoverEvent(static_cast<unsigned long>(getpid())));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
#if defined(__linux__)
    // An abstract name is no file, and it goes away with the old instance.
    if (name.size() + 1 >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path + 1, name.data(), name.size());
    socklen_t len = socklen_t(offsetof(sockaddr_un, sun_path) + 1 + name.size());
#else
    for (char& c : name)
        if (c == '/' || c == '\\') c = '_';
    name = "/tmp/" + name + "-" + std::to_string(getuid());
    if (name.size() + 1 >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path, name.c_str(), name.size() + 1);
    socklen_t len = socklen_t(sizeof(addr));
#endif
    // An ordinary launch finds no listener.
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, reinterpret_cast<const sockaddr*>(&addr), len) != 0) {
        close(fd);
        fd = -1;
    }
    g_ready = fd;
    g_handing = g_ready >= 0;
#endif
    if (g_handing) LOGI("handover: the previous instance waits for the first frames");
    return g_handing;
}

bool HandingOver() { return g_handing; }

void FinishHandover() {
    if (!g_handing.exchange(false)) return;
    OpenGameWindow(false);
#ifdef _WIN32
    SetEvent(g_ready);
    CloseHandle(g_ready);
#else
    // The old instance may be gone after its wait ran out, and a plain write to it would end this process with SIGPIPE.
    const char ready = 1;
#if defined(__linux__)
    while (send(g_ready, &ready, 1, MSG_NOSIGNAL) < 0 && errno == EINTR) {
    }
#else
    int on = 1;
    setsockopt(g_ready, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    while (send(g_ready, &ready, 1, 0) < 0 && errno == EINTR) {
    }
#endif
    close(g_ready);
    g_ready = -1;
#endif
}

}  // namespace app
