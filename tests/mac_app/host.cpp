// The start of a game on a Mac up to the point where its window is open. It prints the presets that the launcher would
// offer, the game code that it loads, the Vulkan library, the icon and what happens to the window. Without --game a
// player at the progress window presses Space, which ticks the delete box, and then Enter.
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "app/app.h"
#include "app/setting_list.h"
#include "audio/audio.h"
#include "bridge/bridge.h"
#include "core/input.h"
#include "kernel/kernel.h"

extern const char kImageSha1[] = GAME_SHA1;

bool SDL_Init(SDL_InitFlags) { return true; }
const char* SDL_GetError() { return ""; }
SDL_DisplayID SDL_GetPrimaryDisplay() { return 1; }
const SDL_DisplayMode* SDL_GetCurrentDisplayMode(SDL_DisplayID) { return nullptr; }
bool SDL_GetDisplayBounds(SDL_DisplayID, SDL_Rect*) { return false; }
float SDL_GetDisplayContentScale(SDL_DisplayID) { return 1.0f; }
// The progress window does not open, and the game's window is only a number.
SDL_Window* SDL_CreateWindow(const char*, int, int, SDL_WindowFlags flags) {
    return reinterpret_cast<SDL_Window*>(flags & SDL_WINDOW_VULKAN ? 1 : 0);
}
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window*) { return SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN; }
bool SDL_GetWindowSizeInPixels(SDL_Window*, int*, int*) { return false; }
bool SDL_SetWindowPosition(SDL_Window*, int, int) { return true; }
SDL_Surface* SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format, void* pixels, int pitch) {
    static SDL_Surface surface;
    surface = {.format = format, .w = width, .h = height, .pitch = pitch, .pixels = pixels};
    return &surface;
}
void SDL_DestroySurface(SDL_Surface*) {}
bool SDL_SetWindowIcon(SDL_Window*, SDL_Surface* icon) {
    if (icon->format != SDL_PIXELFORMAT_RGBA32) return false;
    std::printf("icon %dx%d", icon->w, icon->h);
    for (int i = 0; i < icon->h * icon->pitch; i++)
        std::printf("%s%02x", i % 4 ? "" : " ", static_cast<const Uint8*>(icon->pixels)[i]);
    return std::puts("") >= 0;
}
bool SDL_SetWindowFullscreenMode(SDL_Window*, const SDL_DisplayMode*) { return true; }
bool SDL_SetWindowFullscreen(SDL_Window*, bool) { return true; }
bool SDL_SetWindowBordered(SDL_Window*, bool) { return true; }
bool SDL_SetWindowResizable(SDL_Window*, bool) { return true; }
bool SDL_GetDisplayUsableBounds(SDL_DisplayID, SDL_Rect*) { return false; }
SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window*) { return 1; }
const char* SDL_GetCurrentVideoDriver() { return "cocoa"; }
bool SDL_HideWindow(SDL_Window*) { return true; }
bool SDL_SyncWindow(SDL_Window*) { return true; }
bool SDL_ShowWindow(SDL_Window*) { return std::puts("window shown") >= 0; }
bool SDL_RaiseWindow(SDL_Window*) { return std::puts("window raised") >= 0; }
SDL_Window* SDL_GetKeyboardFocus() {
    std::fflush(stdout);
    std::_Exit(0);
}
bool SDL_DisableScreenSaver() { return true; }
bool SDL_EnableScreenSaver() { return true; }
bool SDL_SetHint(const char*, const char*) { return true; }
bool SDL_ResetHint(const char*) { return true; }
bool SDL_RunOnMainThread(SDL_MainThreadCallback callback, void* data, bool) {
    callback(data);
    return true;
}
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags, const char*, const char* text, SDL_Window*) {
    std::printf("box %s\n", text);
    return true;
}

static bool Press(SDL_Event* e, SDL_Keycode key) {
    *e = {};
    e->type = SDL_EVENT_KEY_DOWN;
    e->key.key = key;
    return true;
}
bool SDL_WaitEventTimeout(SDL_Event* e, Sint32) {
    do std::this_thread::sleep_for(std::chrono::milliseconds(5));
    while (!app::GivenDisc() && app::GameCodeProgress().stage != "Start the game now?");
    return !app::GivenDisc() && Press(e, SDLK_SPACE);
}
bool SDL_PollEvent(SDL_Event* e) {
    static int presses = 0;
    return !presses++ && Press(e, SDLK_RETURN);
}
bool SDL_Vulkan_LoadLibrary(const char* path) {
    std::printf("vulkan %s\n", path ? path : "of the system");
    return true;
}

void audio::SetOutputMode(uint32_t) {}
void bridge::AddLogLine(const char*, size_t) {}
void input::Init() {}
void input::Tick() {}
void input::OnEvent(const SDL_Event&) {}
uint16_t input::HeldOnAnyController() { return 0; }

namespace dispatch {
bool Load(const std::filesystem::path& library) {
    if (!std::filesystem::exists(library)) return false;
    std::printf("library %s\n", library.c_str());
    return true;
}
}  // namespace dispatch

namespace app {

// as both games do: their own setting goes into each preset of the SDK
static bool g_keyboard = true;
static void GameSettings(SettingList& list) {
    list.Add(Toggle("keyboard_mouse", g_keyboard));
    for (const char* preset : {"Recommended", "Original Xbox", "Steam Deck"})
        list.AddPreset({preset, "", {{"keyboard_mouse", "true"}}});
}
static const Launcher kLauncher{.settings = GameSettings};

const GameInfo kGame{.title = L"Test Game",
                     .short_title = L"Test Game",
                     .log = "test",
                     .settings = "settings.toml",
                     .missing = L"No game.",
                     .images = {{"default.xbe", "Game"}},
                     .launcher = &kLauncher};

void StartBridge() {}
void LogSystem() {}
bool OpenSplash() { return false; }
bool StartHandover() { return false; }
LaunchResult RunLauncher(GameFiles&, bool) {
    for (const Preset& preset : Registry().presets) std::printf("preset %s\n", preset.name.c_str());
    return LaunchResult::Skipped;
}

}  // namespace app
