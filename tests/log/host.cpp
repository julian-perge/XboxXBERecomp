#include <chrono>
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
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

#ifdef _WIN32
char g_end[32];
char g_mode[32];

HANDLE g_times = INVALID_HANDLE_VALUE;

char* Put(char* at, const char* text) {
    while (*text) *at++ = *text++;
    return at;
}

char* Put(char* at, unsigned long long number) {
    char digits[24];
    int n = 0;
    do digits[n++] = char('0' + number % 10);
    while (number /= 10);
    while (n) *at++ = digits[--n];
    return at;
}

void Note(const char* what) {
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    char line[128];
    char* at = Put(line, (unsigned long long)GetCurrentProcessId());
    at = Put(Put(Put(Put(at, " "), g_end), " "), what);
    at = Put(Put(at, " "), (unsigned long long)(now.dwHighDateTime) << 32 | now.dwLowDateTime);
    at = Put(at, "\n");
    DWORD written;
    WriteFile(g_times, line, DWORD(at - line), &written, nullptr);
}

LONG AfterTheRuntime(EXCEPTION_POINTERS* e) {
    constexpr DWORD kHeapCorruption = 0xC0000374;
    if (e->ExceptionRecord->ExceptionCode == kHeapCorruption) {
        Note("handled");
        if (!std::strcmp(g_mode, "terminate")) TerminateProcess(GetCurrentProcess(), kHeapCorruption);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void Measure(const std::string& end) {
    std::snprintf(g_end, sizeof(g_end), "%s", end.c_str());
    char path[MAX_PATH] = "";
    GetEnvironmentVariableA("HOST_TIMES", path, sizeof(path));
    g_times = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    GetEnvironmentVariableA("HOST_END", g_mode, sizeof(g_mode));
    if (!std::strcmp(g_mode, "error_mode")) SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(0, AfterTheRuntime);
}
#endif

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

size_t WriteWithoutWaiting(const std::vector<char>& bytes, size_t n) {
#ifdef _WIN32
    DWORD written = 0;
    return WriteFile(GetStdHandle(STD_ERROR_HANDLE), bytes.data(), DWORD(n), &written, nullptr) ? written : 0;
#else
    return size_t(std::max<ssize_t>(write(STDERR_FILENO, bytes.data(), n), 0));
#endif
}

bool FillStderrPipe() {
#ifdef _WIN32
    HANDLE pipe = GetStdHandle(STD_ERROR_HANDLE);
    DWORD no_wait = PIPE_READMODE_BYTE | PIPE_NOWAIT, wait = PIPE_READMODE_BYTE | PIPE_WAIT;
    if (!SetNamedPipeHandleState(pipe, &no_wait, nullptr, nullptr)) return false;
#else
    const int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK)) return false;
#endif
    const std::vector<char> empty_lines(1 << 20, '\n');
    for (size_t n = empty_lines.size(); n; n /= 2) {
        while (WriteWithoutWaiting(empty_lines, n)) {}
    }
#ifdef _WIN32
    return SetNamedPipeHandleState(pipe, &wait, nullptr, nullptr);
#else
    return fcntl(STDERR_FILENO, F_SETFL, flags) == 0;
#endif
}

void WaitUntilWriterHoldsABatch() {
    while (std::ifstream(logx::Path()).peek() == std::ifstream::traits_type::eof()) std::this_thread::yield();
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
#ifdef _WIN32
    Measure(end);
#endif
    const bool stderr_is_full = end == "full_queue";
    if (stderr_is_full && !FillStderrPipe()) return 3;
    logx::Init(dir, "test");
    const std::string pad(size_t(width), 'x');
    for (int i = 1; i <= lines; i++) {
        LOGR("line %d %s", i, pad.c_str());
        if (stderr_is_full && i == 1) WaitUntilWriterHoldsABatch();
    }
    std::puts("written");
    std::fflush(stdout);
#ifdef _WIN32
    Note("crash");
#endif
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
