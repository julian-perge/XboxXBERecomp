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
#include "app/message.h"
#include "app/platform.h"
#include "app/title_image.h"
#include "app/window_rect.h"
#include "audio/audio.h"
#include "core/host.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"

namespace app {

namespace {

SDL_Window* g_window = nullptr;
std::vector<std::string> g_args;
// SDL's video calls belong to the window thread. It keeps these for the threads that only read.
std::atomic<uint32_t> g_client_w{0}, g_client_h{0};
std::atomic<uint32_t> g_desktop_w{0}, g_desktop_h{0};
std::atomic<uint32_t> g_refresh{0};
std::atomic<bool> g_focus{false};

// Returns the value of an argument that is given as "--name value" or "--name=value".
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

// Only the window thread calls this.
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

// Only the window thread calls this.
void FitWindowToDisplay(SDL_DisplayID display) {
    Mode out = Output();
    if (std::strcmp(SDL_GetCurrentVideoDriver(), "offscreen") == 0) {
        SDL_SetWindowSize(g_window, int(std::max(out.width, 1u)), int(std::max(out.height, 1u)));
        return;
    }
    SDL_Rect work{};
    if (!SDL_GetDisplayUsableBounds(display, &work)) return;
    int top, left, bottom, right;
    SDL_GetWindowBordersSize(g_window, &top, &left, &bottom, &right);
    auto r = FitWindow({work.x, work.y, work.w, work.h}, out, left + right, top + bottom);
    SDL_SetWindowSize(g_window, r.w, r.h);
    SDL_SetWindowPosition(g_window, r.x + left, r.y + top);
}

void ApplyNow() {
    DisplayMode display_mode = EffectiveDisplayMode();
    const Settings& s = Get();
    // A window that is held back for a splash or a handover stays hidden.
    bool hidden = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN) != 0;
    SDL_DisplayID display = SDL_GetDisplayForWindow(g_window);
    if (UseFullscreen(display_mode, SDL_GetCurrentVideoDriver())) {
        // Borderless always uses the desktop mode, even with a saved window size.
        SDL_DisplayMode mode{};
        bool own = display_mode == DisplayMode::Fullscreen && s.width && s.height &&
                   SDL_GetClosestFullscreenDisplayMode(display, int(s.width), int(s.height), 0.0f, false, &mode);
        SDL_SetWindowFullscreenMode(g_window, own ? &mode : nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    } else {
        SDL_SetWindowFullscreen(g_window, false);
        bool windowed = display_mode == DisplayMode::Windowed;
        SDL_SetWindowBordered(g_window, windowed);
        SDL_SetWindowResizable(g_window, windowed);
        SDL_Rect bounds{};
        if (windowed) {
            FitWindowToDisplay(display);
        } else if (SDL_GetDisplayBounds(display, &bounds) && bounds.w > 0 && bounds.h > 0) {
            SDL_SetWindowPosition(g_window, bounds.x, bounds.y);
            SDL_SetWindowSize(g_window, bounds.w, bounds.h);
        }
    }
    if (hidden) SDL_HideWindow(g_window);
    SDL_SyncWindow(g_window);
    CacheWindow();
    LOGI("display: mode %u, %ux%u pixels on a %ux%u desktop", uint32_t(display_mode), g_client_w.load(), g_client_h.load(),
         g_desktop_w.load(), g_desktop_h.load());
}

void OpenNow(bool apply) {
    CloseSplash();
    if (apply) ApplyNow();
    SDL_ShowWindow(g_window);
    SDL_RaiseWindow(g_window);
    CacheWindow();
}

// Only the window thread calls this. It returns true to end the run.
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
            if (e.key.scancode == SDL_SCANCODE_F4 && !e.key.repeat) {
                LOGR("audio: %u ms queued, %u output shortfalls", audio::g_queue_ms.load(), audio::g_starved.load());
            }
            break;
        case SDL_EVENT_WINDOW_SHOWN:
            if (e.window.windowID == SDL_GetWindowID(g_window) && EffectiveDisplayMode() == DisplayMode::Windowed)
                FitWindowToDisplay(SDL_GetDisplayForWindow(g_window));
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

void* Window() { return g_window; }

void SetWindowIcon(void* window, const std::vector<uint8_t>& xbe) {
    Picture picture;
    if (!DecodeTitleImage(xbe, picture)) {
        LOGR("icon: none, the xbe has no title image that can be read");
        return;
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(int(picture.width), int(picture.height), SDL_PIXELFORMAT_RGBA32,
                                                 picture.rgba.data(), int(picture.width) * 4);
    if (surface && SDL_SetWindowIcon(static_cast<SDL_Window*>(window), surface))
        LOGR("icon: title image %ux%u", picture.width, picture.height);
    else LOGR("icon: none, %s", SDL_GetError());
    SDL_DestroySurface(surface);
}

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

uint32_t FpsCap() {
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = g_refresh;
    return cap;
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = FpsCap();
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

Size ClientSize() { return {g_client_w, g_client_h}; }

Size DesktopSize() {
    uint32_t w = g_desktop_w, h = g_desktop_h;
    if (!w || !h) return {1280, 720};
    return {w, h};
}

bool HasFocus() { return g_focus; }

}  // namespace platform

}  // namespace app

int main(int argc, char** argv) {
    app::g_args.assign(argv, argv + argc);
    for (int sig : {SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGFPE}) std::signal(sig, app::LogCrash);
    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::find(app::g_args.begin(), app::g_args.end(), "--relaunched") != app::g_args.end();
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    if (app::Preparing()) log += "-setup";
    logx::Init((app::DataDir() / "logs").string(), log, relaunched, !app::Preparing());
    if (app::Preparing()) return app::Prepare();  // before SDL_Init, which puts an icon in the macOS Dock
    app::StartBridge();
    // The settings and the system lines below ask for the desktop's size, which SDL knows once video is up.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOGE("sdl: video failed to start: %s", SDL_GetError());
        return int(app::StartFailure::NoGraphics);
    }
    app::CacheWindow();
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();

    app::GameFiles game;
    app::LaunchResult launch = app::RunLauncher(game, relaunched);
    if (launch == app::LaunchResult::Quit) return 0;
    if (launch == app::LaunchResult::Skipped)
        if (std::optional<app::StartFailure> failure = app::FindGame(game)) return int(*failure);
    if (!app::PrepareGameCode(game)) return int(app::StartFailure::NoGameCode);

    bool splash = app::OpenSplash(), handover = app::StartHandover();

    std::string title = host::Utf8(app::kGame.title);
    std::string vulkan;
#if defined(__APPLE__) && defined(XBE_VULKAN_LIBRARY)
    // SDL looks for the Vulkan loader in the system's own folders. Homebrew's is not in one, and an app brings MoltenVK.
    if (std::filesystem::path contents = app::AppContents(); !contents.empty())
        vulkan = (contents / "Frameworks" / "libMoltenVK.dylib").string();
    else if (std::filesystem::exists(XBE_VULKAN_LIBRARY)) vulkan = XBE_VULKAN_LIBRARY;
#endif
    if (!SDL_Vulkan_LoadLibrary(vulkan.empty() ? nullptr : vulkan.c_str())) {
        LOGE("sdl: no Vulkan loader: %s", SDL_GetError());
        app::ShowError("sdl", "Vulkan was not found on this system.");
        return int(app::StartFailure::NoGraphics);
    }
    // A relaunched instance gets the previous instance's window rectangle from kernel::Relaunch, so it opens on the
    // same monitor.
    SDL_Rect start{SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720};
    long left = 0, top = 0, right = 0, bottom = 0;
    if (const char* from = app::Argument("--window");
        from && std::sscanf(from, "%ld,%ld,%ld,%ld", &left, &top, &right, &bottom) == 4 && right > left && bottom > top)
        start = {int(left), int(top), int(right - left), int(bottom - top)};
    app::g_window = SDL_CreateWindow(title.c_str(), start.w, start.h, SDL_WINDOW_VULKAN | SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN);
    if (!app::g_window) {
        LOGE("sdl: no window: %s", SDL_GetError());
        return int(app::StartFailure::NoGraphics);
    }
    SDL_SetWindowPosition(app::g_window, start.x, start.y);
    app::SetWindowIcon(app::g_window, game.xbe);
    // The renderer reads the cached size at its start, which can come before the window is shown.
    app::CacheWindow();
    // behind a splash the window stays hidden until the game's first frame; handed over, it is set up hidden
    if (handover) {
        app::ApplyNow();
    } else if (!splash) {
        app::ApplyNow();
        SDL_ShowWindow(app::g_window);
#ifdef __APPLE__
        // macOS shows the window behind the app that started the game, such as RecompLauncher.
        SDL_RaiseWindow(app::g_window);
#endif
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
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::DataDir() / hdd).string(),
                      (app::CacheDir() / hdd).string())) {
        app::ShowError("game", "The game failed to start, see the log in the logs folder.");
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
