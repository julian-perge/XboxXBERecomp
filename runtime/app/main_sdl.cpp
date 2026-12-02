// the host off Windows: SDL window, event loop, crash log; the game is described by app::kGame. The build compiles
// this file where it leaves out main.cpp.
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#include "app/app.h"
#include "app/platform.h"
#include "core/host.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"

namespace dispatch {
bool Load(const std::filesystem::path& dll);  // cpu/dispatch.cpp
}

namespace app {

namespace {

SDL_Window* g_window = nullptr;
std::vector<std::string> g_args;
// SDL's video calls belong to the window thread. It keeps these for the threads that only read.
std::atomic<uint32_t> g_client_w{0}, g_client_h{0};
std::atomic<uint32_t> g_desktop_w{0}, g_desktop_h{0};
std::atomic<uint32_t> g_refresh{0};
std::atomic<bool> g_focus{false};

// the value behind an argument, "--name value" or "--name=value"
const char* Argument(const char* name) {
    size_t n = std::strlen(name);
    for (size_t i = 1; i < g_args.size(); i++) {
        const std::string& a = g_args[i];
        if (a == name) return i + 1 < g_args.size() ? g_args[i + 1].c_str() : nullptr;
        if (a.compare(0, n, name) == 0 && a.size() > n && a[n] == '=') return a.c_str() + n + 1;
    }
    return nullptr;
}

// no dump here: the guest registers and return addresses go to the log, and the signal then ends the process
void LogCrash(int sig) {
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        LOGE("signal %d on guest thread %X", sig, t->id);
        kernel::LogGuestStack(*t->ctx, 256);
    } else {
        LOGE("signal %d", sig);
    }
    logx::Flush();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
}

// window thread only
void CacheWindow() {
    int w = 0, h = 0;
    if (g_window) SDL_GetWindowSizeInPixels(g_window, &w, &h);
    g_client_w = uint32_t(std::max(w, 0));
    g_client_h = uint32_t(std::max(h, 0));
    SDL_DisplayID display = g_window ? SDL_GetDisplayForWindow(g_window) : SDL_GetPrimaryDisplay();
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
    SDL_Rect bounds{};
    if (SDL_GetDisplayBounds(display, &bounds) && bounds.w > 0 && bounds.h > 0) {
        g_desktop_w = uint32_t(bounds.w);
        g_desktop_h = uint32_t(bounds.h);
    } else if (mode) {
        g_desktop_w = uint32_t(mode->w);
        g_desktop_h = uint32_t(mode->h);
    }
    g_refresh = mode && mode->refresh_rate > 1 ? uint32_t(std::lround(mode->refresh_rate)) : 0;
}

// window thread only
void ApplyNow() {
    const Settings& s = Get();
    bool hidden = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN) != 0;  // a window held back for a splash or handover stays so
    SDL_DisplayID display = SDL_GetDisplayForWindow(g_window);
    if (s.display_mode == DisplayMode::Fullscreen) {
        // a size no mode of the display has, and no size, are the desktop's own mode
        SDL_DisplayMode mode{};
        bool own = s.width && s.height &&
                   SDL_GetClosestFullscreenDisplayMode(display, int(s.width), int(s.height), 0.0f, false, &mode);
        SDL_SetWindowFullscreenMode(g_window, own ? &mode : nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    } else {
        SDL_SetWindowFullscreen(g_window, false);
        bool windowed = s.display_mode == DisplayMode::Windowed;
        SDL_SetWindowBordered(g_window, windowed);
        SDL_SetWindowResizable(g_window, windowed);
        SDL_Rect bounds{};
        SDL_GetDisplayBounds(display, &bounds);
        if (windowed) {
            Mode out = Output();
            SDL_SetWindowSize(g_window, int(std::max(out.width, 1u)), int(std::max(out.height, 1u)));
            SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        } else if (bounds.w > 0 && bounds.h > 0) {
            SDL_SetWindowPosition(g_window, bounds.x, bounds.y);
            SDL_SetWindowSize(g_window, bounds.w, bounds.h);
        }
    }
    if (hidden) SDL_HideWindow(g_window);
    SDL_SyncWindow(g_window);
    CacheWindow();
    LOGI("display: mode %u, %ux%u pixels on a %ux%u desktop", uint32_t(s.display_mode), g_client_w.load(), g_client_h.load(),
         g_desktop_w.load(), g_desktop_h.load());
}

void OpenNow(bool apply) {
    CloseSplash();
    if (apply) ApplyNow();
    SDL_ShowWindow(g_window);
    SDL_RaiseWindow(g_window);
    CacheWindow();
}

// window thread; true ends the run
bool OnEvent(const SDL_Event& e) {
    if (ImGui::GetCurrentContext()) {
        std::lock_guard lock(UiLock());
        ImGui_ImplSDL3_ProcessEvent(&e);
    }
    // GameInfo::message takes Win32 messages, and there are none here.
    input::OnEvent(e);
    switch (e.type) {
        case SDL_EVENT_QUIT:
            return true;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            return e.window.windowID == SDL_GetWindowID(g_window);
        case SDL_EVENT_KEY_DOWN:
            if (e.key.scancode == SDL_SCANCODE_F3 && !e.key.repeat) DumpThreads();
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (e.window.windowID == SDL_GetWindowID(g_window)) g_focus = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
            CacheWindow();
            break;
    }
    return false;
}

}  // namespace

std::filesystem::path ExeDir() {
    std::string exe = host::ExePath();
    return exe.empty() ? std::filesystem::current_path() : std::filesystem::path(exe).parent_path();
}

int Instance() {
    static const int n = [] {
        const char* v = Argument("--instance");
        return v ? std::max(0, std::min(8, std::atoi(v))) : 0;
    }();
    return n;
}

// the tables are linked into this executable: there is no library to build or to load
bool PrepareGameCode(const GameFiles&) { return dispatch::Load({}); }

void* Window() { return g_window; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() {
    SDL_RunOnMainThread([](void*) { ApplyNow(); }, nullptr, false);
}

void OpenGameWindow(bool apply) {
    SDL_RunOnMainThread([](void* p) { OpenNow(*static_cast<bool*>(p)); }, &apply, true);
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = g_refresh;
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    while (clock::now() + std::chrono::milliseconds(2) < next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (clock::now() < next) std::this_thread::yield();
}

namespace platform {

NativeWindow NativeHandle() { return g_window; }
SDL_Window* SdlWindow() { return g_window; }
Size ClientSize() { return {g_client_w, g_client_h}; }

Size DesktopSize() {
    uint32_t w = g_desktop_w, h = g_desktop_h;
    if (!w || !h) return {1280, 720};
    return {w, h};
}

bool HasFocus() { return g_focus; }
bool IsVisible() { return g_window && !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN); }
bool IsMinimized() { return g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED); }

void SetVisible(bool visible) {
    if (visible) SDL_ShowWindow(g_window);
    else SDL_HideWindow(g_window);
}

void Raise() { SDL_RaiseWindow(g_window); }

void SetCursorVisible(bool visible) {
    if (visible) SDL_ShowCursor();
    else SDL_HideCursor();
}

bool CursorVisible() { return SDL_CursorVisible(); }

}  // namespace platform

}  // namespace app

int main(int argc, char** argv) {
    app::g_args.assign(argv, argv + argc);
    for (int sig : {SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGFPE}) std::signal(sig, app::LogCrash);
    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::find(app::g_args.begin(), app::g_args.end(), "--relaunched") != app::g_args.end();
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    logx::Init((app::ExeDir() / "logs").string(), log, relaunched);
    // The settings and the system lines below ask for the desktop's size, which SDL knows once video is up.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOGE("sdl: video failed to start: %s", SDL_GetError());
        return 1;
    }
    app::CacheWindow();
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();

    app::GameFiles game;
    if (!app::FindGame(game)) return 1;
    if (!app::PrepareGameCode(game)) return 1;

    bool splash = app::OpenSplash(), handover = app::StartHandover();

    std::string title = host::Utf8(app::kGame.title), short_title = host::Utf8(app::kGame.short_title);
    const char* vulkan = nullptr;
#if defined(__APPLE__) && defined(XBE_VULKAN_LIBRARY)
    // SDL looks for the Vulkan loader in the system's own folders, and Homebrew's is not in one.
    if (std::filesystem::exists(XBE_VULKAN_LIBRARY)) vulkan = XBE_VULKAN_LIBRARY;
#endif
    if (!SDL_Vulkan_LoadLibrary(vulkan)) {
        LOGE("sdl: no Vulkan loader: %s", SDL_GetError());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, short_title.c_str(), "Vulkan was not found on this system.", nullptr);
        return 1;
    }
    // relaunched: the previous instance's window (kernel::Relaunch), so this one opens on the same monitor
    SDL_Rect start{SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720};
    long left = 0, top = 0, right = 0, bottom = 0;
    if (const char* from = app::Argument("--window");
        from && std::sscanf(from, "%ld,%ld,%ld,%ld", &left, &top, &right, &bottom) == 4 && right > left && bottom > top)
        start = {int(left), int(top), int(right - left), int(bottom - top)};
    app::g_window = SDL_CreateWindow(title.c_str(), start.w, start.h, SDL_WINDOW_VULKAN | SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN);
    if (!app::g_window) {
        LOGE("sdl: no window: %s", SDL_GetError());
        return 1;
    }
    SDL_SetWindowPosition(app::g_window, start.x, start.y);
    // behind a splash the window stays hidden until the game's first frame; handed over, it is set up hidden
    if (handover) {
        app::ApplyNow();
    } else if (!splash) {
        app::ApplyNow();
        SDL_ShowWindow(app::g_window);
        app::CacheWindow();
    }
    app::g_focus = SDL_GetKeyboardFocus() == app::g_window;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplSDL3_InitForVulkan(app::g_window);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_window);
    std::string hdd = app::Instance() > 1 ? "hdd" + std::to_string(app::Instance()) : "hdd";
    if (app::Instance()) SDL_SetWindowTitle(app::g_window, (title + " [" + std::to_string(app::Instance()) + "]").c_str());
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd).string())) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, short_title.c_str(),
                                 "The game failed to start, see the log in the logs folder.", app::g_window);
        return 1;
    }

    // This loop alone pumps SDL: the controllers' state, and what other threads hand to SDL_RunOnMainThread, wait for
    // its next turn, so a turn is shorter than a frame.
    for (bool quit = false; !quit;) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 4)) {
            do quit = app::OnEvent(e);
            while (!quit && SDL_PollEvent(&e));
        }
        input::Tick();
    }
    logx::Flush();
    kernel::Shutdown(0);
}
