#include <iostream>

#include "app/app.h"
#include "app/platform.h"
#include "app/window_rect.h"
#include "audio/audio.h"
#include "core/log.h"
#include "gpu/backend.h"

void logx::Write(Level, const char*, ...) {}
void audio::SetOutputMode(uint32_t) {}
#ifdef _WIN32
bool gpu::D3D12Supported() { return false; }
void* app::Window() { return nullptr; }
#else
app::platform::Size app::platform::DesktopSize() { return {}; }
app::platform::Size app::platform::ClientSize() { return {}; }
#endif

namespace app {

const GameInfo kGame{.settings = "settings.toml"};
std::filesystem::path DataDir() { return "."; }
std::filesystem::path ExeDir() { return "."; }

constexpr bool CheckModes(std::string_view driver, bool borderless_uses_fullscreen) {
    return !UseFullscreen(DisplayMode::Windowed, driver) &&
           UseFullscreen(DisplayMode::Fullscreen, driver) &&
           UseFullscreen(DisplayMode::Borderless, driver) == borderless_uses_fullscreen;
}

static_assert(CheckModes("wayland", true));
static_assert(CheckModes("cocoa", true));
static_assert(CheckModes("x11", false));
static_assert(CheckModes("windows", false));
static_assert(CheckModes("offscreen", false));

}

constexpr bool Fits(app::Mode screen, app::Mode size) {
    app::WindowRect work{-int(screen.width), 20, int(screen.width), int(screen.height) - 48};
    auto r = app::FitWindow(work, size, 16, 47);
    int w = r.w + 16, h = r.h + 47;
    if (r.x < work.x || r.y < work.y || r.x + w > work.x + work.w || r.y + h > work.y + work.h) return false;
    if (r.x != work.x + (work.w - w) / 2 || r.y != work.y + (work.h - h) / 2) return false;
    if (int(size.width) + 16 <= work.w && int(size.height) + 47 <= work.h)
        return r.w == int(size.width) && r.h == int(size.height);
    int error = r.w * int(size.height) - r.h * int(size.width);
    return (w == work.w || h == work.h) && error < int(size.width) && error > -int(size.height);
}

static_assert([] {
    for (app::Mode screen : {app::Mode{1366, 768}, {1920, 1080}, {2560, 1440}})
        for (app::Mode size : {screen, {1280, 720}, {1280, 800}, {1600, 900}, {1920, 1080},
                               {2560, 1440}, {3840, 2160}, {3440, 1440}})
            if (!Fits(screen, size)) return false;
    return true;
}());

int main() {
    app::Load();
    auto out = app::Output();
    auto desktop = app::Desktop();
    app::Save();
    constexpr const char* names[] = {"fullscreen", "borderless", "windowed"};
    std::cout << names[int(app::EffectiveDisplayMode())] << ' ';
    if (out.width == desktop.width && out.height == desktop.height) std::cout << "desktop";
    else std::cout << out.width << 'x' << out.height;
    app::Get().width = app::Get().height = 0;
    auto unset = app::Output();
    return unset.width == desktop.width && unset.height == desktop.height ? 0 : 1;
}
