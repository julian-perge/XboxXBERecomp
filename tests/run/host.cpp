#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#endif

static FILE* g_log = stdout;

static void Say(const char* line) {
    std::fprintf(g_log, "%s\n", line);
    std::fflush(g_log);
}

[[noreturn]] static void Leave(int code) {
#ifdef _WIN32
    ExitProcess(code);
#else
    _exit(code);
#endif
}

#ifdef _WIN32
static bool g_ignores;

static LRESULT CALLBACK OnMessage(HWND window, UINT message, WPARAM wide, LPARAM low) {
    if (message == WM_CLOSE) {
        if (!g_ignores) Leave(0);
        return 0;
    }
    return DefWindowProcW(window, message, wide, low);
}

static void Stay(bool ignores) {
    g_ignores = ignores;
    WNDCLASSW kind{};
    kind.lpfnWndProc = OnMessage;
    kind.lpszClassName = L"stand-in game";
    RegisterClassW(&kind);
    CreateWindowExW(WS_EX_NOACTIVATE, kind.lpszClassName, L"stand-in game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100, nullptr, nullptr, nullptr, nullptr);
    Say("ready");
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
}
#else
static void Stay(bool ignores) {
    for (int number : {SIGTERM, SIGINT}) std::signal(number, ignores ? SIG_IGN : +[](int) { _exit(0); });
    Say("ready");
    for (;;) pause();
}

static int BuildCodeOfApp(const std::string& game) {
    std::string data = std::getenv("RECOMPLAUNCHER_DATA");
    char xbe[64] = {};
    if (FILE* file = std::fopen((game + "/default.xbe").c_str(), "r")) {
        std::fgets(xbe, sizeof xbe, file);
        std::fclose(file);
    }
    if (std::strcmp(xbe, "an XBE that does not build") == 0) return 1;
    bool ends = std::strcmp(xbe, "an XBE that builds for ever") != 0;
    mkdir((data + "/build").c_str(), 0755);
    FILE* built = std::fopen((data + (ends ? "/build/Game.dylib" : "/build/pid")).c_str(), "w");
    std::fprintf(built, "%d\n", getpid());
    std::fclose(built);
    if (!ends) Stay(false);
    return 0;
}
#endif

int main(int count, char** words) {
#ifdef _WIN32
    _mkdir("logs");
    g_log = std::fopen("logs/game.log", "w");
    Say("audio: XBE_MUTE");
#endif
    std::string act = count > 1 ? words[1] : "";
#ifndef _WIN32
    if (act == "--prepare") return BuildCodeOfApp(std::string(words[2]).substr(std::strlen("--game=")));
    if (act == "killed") std::raise(SIGKILL);
#endif
    int code = count > 2 ? std::atoi(words[2]) : 0;
    if (act == "ends") {
        Say("ready");
        return code;
    }
    if (act == "last-line") {
        Say("ready");
        std::this_thread::sleep_for(std::chrono::milliseconds(code));
        Say("the last line");
        Leave(3);
    }
    if (act == "variables") {
        for (int i = 2; i < count; ++i) {
            const char* value = std::getenv(words[i]);
            Say((std::string(words[i]) + "=" + (value ? value : "(not set)")).c_str());
        }
        return 0;
    }
    if (act == "crashes") Say("[ 1.0] guest trap at 0x00012340");
    Stay(act == "ignores");
}
