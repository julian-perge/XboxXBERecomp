#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#include "core/log.h"

namespace {

bool g_corrupt_heap_in_bridge = false;

void LogCrash(int sig) {
    LOGE("signal %d", sig);
    logx::Flush();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void CorruptHeap() {
#ifdef _WIN32
    char* p = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, 64));
    std::memset(p - 16, 0x41, 128);
    HeapFree(GetProcessHeap(), 0, p);
#endif
}

void ReportCorruptHeap() {
#ifdef _WIN32
    constexpr DWORD kHeapCorruption = 0xC0000374;
    RaiseException(kHeapCorruption, EXCEPTION_NONCONTINUABLE, 0, nullptr);
#endif
}

}  // namespace

namespace bridge {
void AddLogLine(const char*, size_t) {
    if (g_corrupt_heap_in_bridge) ReportCorruptHeap();
}
}  // namespace bridge

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    const std::string dir = argv[1], end = argv[2];
    const int lines = std::atoi(argv[3]), width = std::atoi(argv[4]);
    std::signal(SIGABRT, LogCrash);
    std::signal(SIGSEGV, LogCrash);
    logx::Init(dir, "test");
    const std::string pad(size_t(width), 'x');
    for (int i = 1; i <= lines; i++) LOGR("line %d %s", i, pad.c_str());
    std::puts("written");
    std::fflush(stdout);
    if (end == "segv") {
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    }
    if (end == "abort") std::abort();
    if (end == "heap") CorruptHeap();
    if (end == "heap_in_bridge") {
        g_corrupt_heap_in_bridge = true;
        LOGR("into the bridge");
    }
    if (end == "exit") logx::Exit(0);
    return 0;
}
