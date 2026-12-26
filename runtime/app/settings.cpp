// the settings file beside the exe
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

#include <toml++/toml.hpp>

#include "app/app.h"
#include "app/setting_list.h"
#ifndef _WIN32
#include "app/platform.h"
#endif
#include "audio/audio.h"
#include "core/log.h"
#include "gpu/backend.h"

namespace app {

namespace {

// by Renderer
const char* kRenderers[] = {"d3d11", "d3d12", "vulkan"};

// settings files before the renderer key had direct3d = 11 or 12
Renderer ParseRenderer(const toml::table& t, Renderer fallback) {
    std::string name = t["renderer"].value_or(std::string());
    for (uint32_t i = 0; i < std::size(kRenderers); i++) {
        if (name == kRenderers[i]) return Renderer(i);
    }
    if (auto old = t["direct3d"].value<int64_t>()) return *old == 11 ? Renderer::D3D11 : Renderer::D3D12;
    return fallback;
}

// by Aspect, Auto has none
const float kAspects[] = {0.0f, 4.0f / 3.0f, 16.0f / 9.0f, 16.0f / 10.0f, 21.0f / 9.0f, 32.0f / 9.0f};
constexpr float kWide = 16.0f / 9.0f;  // the title's own widescreen picture

std::filesystem::path File() { return DataDir() / kGame.settings; }

}  // namespace

// Wine and Proton run Vulkan natively and Direct3D through a translation layer
Renderer DefaultRenderer() {
#ifdef _WIN32
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) return Renderer::Vulkan;
    return gpu::D3D12Supported() ? Renderer::D3D12 : Renderer::D3D11;
#else
    return Renderer::Vulkan;
#endif
}

Settings& Get() {
    static Settings s;
    return s;
}

void Load() {
    Settings& s = Get();
    SettingList& list = Registry();
    toml::table t;
    try {
        t = toml::parse_file(File().string());
    } catch (...) {
        return;
    }
    s.renderer = ParseRenderer(t, s.renderer);
    for (SettingDef& def : list.settings) {
        if (!def.in_file || !def.set) continue;
        const toml::node* node = t.get(def.key);
        if (!node) continue;
        if (auto b = node->value_exact<bool>()) def.set(*b ? "true" : "false");
        else if (auto n = node->value_exact<int64_t>()) def.set(std::to_string(*n));
        else if (auto str = node->value_exact<std::string>()) def.set(*str);
    }
#ifndef _WIN32
    s.renderer = Renderer::Vulkan;  // A settings file from Windows may name a Direct3D renderer.
#endif
    if (kGame.load) kGame.load(&t);
#ifndef _WIN32
    // Earlier releases offered 1 and 2 here too. RecompLauncher shows such a value as a bare number and marks no
    // choice, so the file takes the value that plays.
    if (auto saved = t["audio_output"].value<int64_t>(); saved && *saved != s.audio_output) Save();
#endif
    audio::SetOutputMode(s.audio_output);
}

bool SettingsFileExists() {
    std::error_code ec;
    return std::filesystem::exists(File(), ec);
}

namespace {

toml::table Table() {
    toml::table t;
    for (const SettingDef& def : Registry().settings) {
        if (!def.in_file || !def.get) continue;
        std::string value = def.get();
        int64_t n = 0;
        bool number = def.kind == SettingKind::Number || (def.kind == SettingKind::Choice && def.numeric);
        if (def.kind == SettingKind::Toggle) t.insert(def.key, value == "true");
        else if (number && std::from_chars(value.data(), value.data() + value.size(), n).ec == std::errc()) t.insert(def.key, n);
        else t.insert(def.key, value);
    }
    if (kGame.save) kGame.save(&t);
    return t;
}

}  // namespace

// written beside the real file and renamed over it, so a crash mid save keeps the old settings
void Save() {
    std::filesystem::path tmp = File();
    tmp += ".tmp";
    std::ofstream f(tmp);
    // RecompLauncher only recognizes double quotes when it edits a value with spaces.
    constexpr auto flags = toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings;
    f << toml::toml_formatter{Table(), flags} << "\n";
    f.close();
#ifdef _WIN32
    if (f) MoveFileExW(tmp.c_str(), File().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    std::error_code ec;
    if (f) std::filesystem::rename(tmp, File(), ec);
#endif
}

void LogSettings() {
    std::ostringstream text;
    text << Table();
    std::istringstream lines(text.str());
    LOGR("Settings:");
    for (std::string line; std::getline(lines, line);)
        if (!line.empty()) LOGR("  %s", line.c_str());
}

Mode Desktop() {
#ifdef _WIN32
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    // The display of Windows Sandbox has no mode in the registry: the call succeeds there and gives 0x0. The size of
    // the primary screen stands in.
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm) &&
        dm.dmPelsWidth && dm.dmPelsHeight)
        return {dm.dmPelsWidth, dm.dmPelsHeight};
    return {uint32_t(GetSystemMetrics(SM_CXSCREEN)), uint32_t(GetSystemMetrics(SM_CYSCREEN))};
#else
    platform::Size desk = platform::DesktopSize();
    return {desk.width, desk.height};
#endif
}

DisplayMode EffectiveDisplayMode() {
    static const bool big_picture = [] {
        const char* mode = std::getenv("RECOMPLAUNCHER_MODE");
        return mode && std::string_view(mode) == "bigpicture";
    }();
    return big_picture ? DisplayMode::Borderless : Get().display_mode;
}

Mode Output() {
    const Settings& s = Get();
    DisplayMode mode = EffectiveDisplayMode();
    if (mode != DisplayMode::Borderless && s.width && s.height) return {s.width, s.height};
#ifndef _WIN32
    platform::Size client = platform::ClientSize();
    if (mode == DisplayMode::Borderless && client.width && client.height) return {client.width, client.height};
#endif
    return Desktop();
}

// Output for every frame: the desktop mode lookup reads the registry, so it runs again only when the resolution
// setting, the display mode or the window's monitor changes
Mode CachedOutput() {
    struct Key {
        uint32_t width;
        uint32_t height;
        DisplayMode display_mode;
#ifdef _WIN32
        HMONITOR monitor;
#else
        uint64_t desktop;  // the window thread keeps the size of the window's display, which changes with the display
        uint64_t client;
#endif
        bool operator==(const Key&) const = default;
    };
    static std::mutex lock;
    static Key key{};
    static Mode mode{};
    const Settings& s = Get();
#ifdef _WIN32
    Key now{s.width, s.height, EffectiveDisplayMode(), MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY)};
#else
    platform::Size desk = platform::DesktopSize();
    platform::Size client = platform::ClientSize();
    Key now{s.width, s.height, EffectiveDisplayMode(), uint64_t(desk.width) << 32 | desk.height,
            uint64_t(client.width) << 32 | client.height};
#endif
    std::lock_guard<std::mutex> guard(lock);
    if (!(now == key) || !mode.height) {
        key = now;
        mode = Output();
    }
    return mode;
}

// asked per frame and per HUD quad: CachedOutput costs a monitor lookup, the registry only on a change
bool Widescreen() {
    Aspect chosen = Get().aspect_ratio;
    if (chosen != Aspect::Auto) return chosen != Aspect::A4x3;  // every other choice is 3:2 or wider
    Mode m = CachedOutput();
    return m.width * 2 >= m.height * 3;  // 3:2 or wider
}

float HostAspect() {
    const Settings& s = Get();
    if (!kGame.hor_plus || !s.ultrawide) return 0.0f;
    float aspect = kAspects[uint32_t(s.aspect_ratio)];
    if (s.aspect_ratio == Aspect::Auto) {
        Mode m = CachedOutput();
        aspect = m.height ? float(m.width) / float(m.height) : kWide;
    }
    // A 16:9 output can differ from 16/9 in the last bits, and a frame one column wider helps nobody.
    return aspect > kWide * 1.01f ? std::min(aspect, kWide * 4.0f) : 0.0f;
}

float AspectWiden() {
    float aspect = HostAspect();
    return aspect > 0.0f ? aspect / kWide : 1.0f;
}

float TargetAspect() {
    float aspect = HostAspect();
    if (aspect > 0.0f) return aspect;
    return Widescreen() ? kWide : 4.0f / 3.0f;
}

uint32_t PaperWhiteNits() { return std::clamp(Get().hdr_paper_white, 80u, 480u); }

uint32_t PeakNits() {
    uint32_t peak = Get().hdr_peak;
    return peak ? std::clamp(peak, 80u, 10000u) : 0;
}

namespace {

std::mutex g_hdr_lock;  // the renderer sets the status, the game's panel reads it
#ifdef _WIN32
HdrStatus g_hdr{false, false, 0, "the renderer has not started"};
#else
HdrStatus g_hdr{false, false, 0, "HDR output is on Windows only"};
#endif

}  // namespace

HdrStatus Hdr() {
    std::lock_guard<std::mutex> guard(g_hdr_lock);
    return g_hdr;
}

void SetHdr(const HdrStatus& status) {
    std::lock_guard<std::mutex> guard(g_hdr_lock);
    g_hdr = status;
}

float RenderScale(uint32_t guest_height) {
    float h = CachedOutput().height * (Get().render_percent / 100.0f);
    return guest_height ? std::max(h / guest_height, 0.1f) : 1.0f;
}

}  // namespace app
