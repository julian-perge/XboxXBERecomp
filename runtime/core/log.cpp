#include "core/log.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "bridge/bridge.h"
#include "core/diag.h"

namespace fs = std::filesystem;

namespace logx {

static std::string g_path;
static auto g_start = std::chrono::steady_clock::now();

constexpr size_t kQueueBytes = 8 << 20;

struct Queue {
    std::mutex mutex;
    std::condition_variable filled;
    std::string text;
    size_t lost = 0;
    Queue() { text.reserve(kQueueBytes); }
};

struct Outputs {
    std::mutex mutex;
    FILE* file = nullptr;
    bool to_stderr = true;
    std::string batch;
    Outputs() { batch.reserve(kQueueBytes); }
};

static Queue& g_queue = *new Queue;
static Outputs& g_outputs = *new Outputs;
static std::mutex g_line_order;

static void WriteOutputs(const char* text, size_t n) {
    if (g_outputs.file) std::fwrite(text, 1, n, g_outputs.file);
    if (g_outputs.to_stderr) std::fwrite(text, 1, n, stderr);
}

static void StartWriter() {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::thread([] {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(g_queue.mutex);
                g_queue.filled.wait(lock, [] { return !g_queue.text.empty(); });
            }
            Flush();
        }
    }).detach();
    std::atexit(Flush);
#ifdef _WIN32
    // Windows ends a process with a corrupt heap without calling the unhandled exception filter, only vectored
    // handlers: https://github.com/chromium/crashpad/blob/main/client/crashpad_client_win.cc
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* e) -> LONG {
        constexpr DWORD kHeapCorruption = 0xC0000374;
        if (e->ExceptionRecord->ExceptionCode == kHeapCorruption) Flush();
        return EXCEPTION_CONTINUE_SEARCH;
    });
#endif
}

static void OpenUnbuffered(const char* mode) {
    g_outputs.file = std::fopen(g_path.c_str(), mode);
    if (g_outputs.file) std::setvbuf(g_outputs.file, nullptr, _IONBF, 0);
}

constexpr int kKeep = 30;

// the run number of prefix_NNN.log, 0 for another name
static int RunNumber(const fs::path& file, const std::string& prefix) {
    std::string name = file.filename().string();
    if (file.extension() != ".log" || name.size() <= prefix.size() + 1 || name.compare(0, prefix.size() + 1, prefix + "_"))
        return 0;
    return std::atoi(name.c_str() + prefix.size() + 1);
}

void Init(const std::string& dir, const std::string& prefix, bool append, bool to_stderr) {
    g_outputs.to_stderr = to_stderr;
    StartWriter();
    std::lock_guard<std::mutex> writing(g_outputs.mutex);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!kVerbose) {
        g_path = (fs::path(dir) / (prefix + ".log")).string();
        OpenUnbuffered(append ? "a" : "w");
        return;
    }
    std::vector<std::pair<int, fs::path>> runs;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (int n = RunNumber(e.path(), prefix)) runs.emplace_back(n, e.path());
    std::sort(runs.begin(), runs.end());
    for (size_t i = 0; i + kKeep <= runs.size(); i++) fs::remove(runs[i].second, ec);
    char name[256];
    std::snprintf(name, sizeof(name), "%s_%03d.log", prefix.c_str(), runs.empty() ? 1 : runs.back().first + 1);
    g_path = (fs::path(dir) / name).string();
    OpenUnbuffered("w");
}

const std::string& Path() { return g_path; }

void Write(Level lv, const char* fmt, ...) {
    if (!kVerbose && lv < Level::Error) return;
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    static const char* names[] = {"debug", "info", "warn", "error", "info"};
    auto tid = std::hash<std::thread::id>()(std::this_thread::get_id()) & 0xFFFF;
    std::lock_guard<std::mutex> ordered(g_line_order);
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    char line[4300];
    int n = kVerbose ? std::snprintf(line, sizeof(line), "[%9.3f] [%s] [t%04zx] %s\n", t, names[int(lv)], size_t(tid), msg)
                     : std::snprintf(line, sizeof(line), "[%9.3f] %s%s\n", t, lv == Level::Error ? "error: " : "", msg);
    n = std::min(n, int(sizeof(line)) - 1);
    {
        std::lock_guard<std::mutex> lock(g_queue.mutex);
        if (g_queue.text.size() + size_t(n) > kQueueBytes) g_queue.lost++;
        else g_queue.text.append(line, size_t(n));
    }
    g_queue.filled.notify_one();
    if (diag::Bridge()) bridge::AddLogLine(line, size_t(n));
}

void Flush() {
    std::lock_guard<std::mutex> writing(g_outputs.mutex);
    g_outputs.batch.clear();
    size_t lost;
    {
        std::lock_guard<std::mutex> lock(g_queue.mutex);
        g_outputs.batch.swap(g_queue.text);
        lost = std::exchange(g_queue.lost, 0);
    }
    if (!g_outputs.batch.empty()) WriteOutputs(g_outputs.batch.data(), g_outputs.batch.size());
    if (lost) {
        char line[64];
        WriteOutputs(line, size_t(std::snprintf(line, sizeof(line), "log: %zu lines lost, the log was blocked\n", lost)));
    }
}

void Exit(int code) {
    Flush();
    std::_Exit(code);
}

}  // namespace logx
