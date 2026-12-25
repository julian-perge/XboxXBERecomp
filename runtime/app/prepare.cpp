// What a launcher tells the game: the command line, and the folder that the game writes to.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include "core/host.h"
#endif

#include <cstdlib>

#include "app/app.h"
#include "app/message.h"

namespace app {

namespace fs = std::filesystem;

const std::vector<std::string>& Arguments() {
    static const std::vector<std::string> args = [] {
#ifdef _WIN32
        std::vector<std::string> list;
        int count = 0;
        if (wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
            for (int i = 0; i < count; i++) list.push_back(Utf8FromWide(wide[i]));
            LocalFree(wide);
        }
        return list;
#else
        return host::CommandLine();
#endif
    }();
    return args;
}

std::optional<std::string> ArgumentValue(const std::string& name) {
    const std::vector<std::string>& args = Arguments();
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == name) return i + 1 < args.size() ? args[i + 1] : std::string();
        if (args[i].rfind(name + "=", 0) == 0) return args[i].substr(name.size() + 1);
    }
    return std::nullopt;
}

namespace {

// the folder that --data or the variable names, empty without one
const fs::path& GivenDataDir() {
    static const fs::path dir = [] {
        fs::path given = PathFromUtf8(ArgumentValue("--data").value_or(std::string()));
#ifdef _WIN32
        if (const wchar_t* v = _wgetenv(L"RECOMPLAUNCHER_DATA"); given.empty() && v) given = v;
#else
        if (const char* v = std::getenv("RECOMPLAUNCHER_DATA"); given.empty() && v) given = v;
#endif
        std::error_code ec;
        return given.empty() ? given : fs::absolute(given, ec).lexically_normal();
    }();
    return dir;
}

}  // namespace

bool HasDataDir() { return !GivenDataDir().empty(); }
fs::path DataDir() { return HasDataDir() ? GivenDataDir() : ExeDir(); }
fs::path CacheDir() { return HasDataDir() ? GivenDataDir() / "cache" : ExeDir(); }

}  // namespace app
