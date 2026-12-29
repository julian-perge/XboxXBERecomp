#if !defined(_WIN32)
#include "core/host.h"

#include <pthread.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>

#include <climits>
#include <cstdint>
#include <cstdlib>
#else
#include <cstdio>
#endif

namespace host {

std::string ExePath() {
#if defined(__APPLE__)
    char path[PATH_MAX] = {};
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0) return {};
    char real[PATH_MAX] = {};
    return realpath(path, real) ? std::string(real) : std::string(path);
#else
    char self[4096] = {};
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) return {};
    return {self, size_t(n)};
#endif
}

std::vector<std::string> CommandLine() {
    std::vector<std::string> args;
#if defined(__APPLE__)
    char** argv = *_NSGetArgv();
    for (int i = 0, n = *_NSGetArgc(); i < n; i++) args.emplace_back(argv[i] ? argv[i] : "");
#else
    if (FILE* f = std::fopen("/proc/self/cmdline", "rb")) {
        std::string cmd;
        char buf[1024];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) cmd.append(buf, got);
        std::fclose(f);
        for (size_t at = 0; at < cmd.size();) {
            size_t end = cmd.find('\0', at);
            if (end == std::string::npos) end = cmd.size();
            args.emplace_back(cmd, at, end - at);
            at = end + 1;
        }
    }
#endif
    return args;
}

std::string Utf8(const std::wstring& wide) {
    std::string out;
    for (wchar_t w : wide) {
        char32_t c = char32_t(w);
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += char(0xE0 | (c >> 12));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xF0 | (c >> 18));
            out += char(0x80 | ((c >> 12) & 0x3F));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

void NameThread(const char* name) {
#if defined(__APPLE__)
    pthread_setname_np(name);
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

}  // namespace host
#endif
