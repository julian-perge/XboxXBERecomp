// The disc check at the start of a game, with a message box that counts its calls and answers No. It prints the number
// of boxes and ends with the code of the failure. With --ask it asks the two kinds of question instead.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include <cstdio>
#include <cstring>

static int g_boxes = 0;

#ifdef _WIN32
static int CountedBox(HWND, const wchar_t*, const wchar_t*, UINT) {
    g_boxes++;
    return IDNO;
}
#define MessageBoxW CountedBox
#else
bool SDL_RunOnMainThread(void (*callback)(void*), void* userdata, bool) {
    callback(userdata);
    return true;
}
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags, const char*, const char*, SDL_Window*) { return ++g_boxes; }
bool SDL_ShowMessageBox(const SDL_MessageBoxData*, int* button) {
    *button = 0;
    return ++g_boxes;
}
#endif

#include "app/message.cpp"
#include "bridge/bridge.h"

extern const char kImageSha1[] = GAME_SHA1;

namespace bridge {
void AddLogLine(const char*, size_t) {}
}  // namespace bridge

namespace app {

const GameInfo kGame{.title = L"Test Game", .short_title = L"Test Game", .log = "test", .missing = L"No game in assets."};

Renderer DefaultRenderer() { return Renderer::Vulkan; }
std::filesystem::path ExeDir() { return std::filesystem::current_path(); }
Settings& Get() {
    static Settings settings;
    return settings;
}

static std::optional<std::filesystem::path> g_disc;
const std::optional<std::filesystem::path>& GivenDisc() { return g_disc; }

}  // namespace app

int main(int argc, char** argv) {
    logx::Init("logs", "test", false, true);
    if (argc > 2 && std::strcmp(argv[1], "--game") == 0) app::g_disc = argv[2];
    if (std::strcmp(argv[argc - 1], "--ask") == 0) {
        bool stop = app::Ask("Stop?", app::Unattended::AnswersYes), start = app::Ask("Start anyway?", app::Unattended::WaitsForAPerson);
        std::printf("stop %d, start anyway %d, boxes %d\n", stop, start, g_boxes);
        return 0;
    }
    app::GameFiles game;
    std::optional<app::StartFailure> failure = app::FindGame(game);
    std::printf("boxes %d\n", g_boxes);
    return failure ? int(*failure) : 0;
}
