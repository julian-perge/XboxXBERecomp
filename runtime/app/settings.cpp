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
#include <fstream>
#include <mutex>
#include <sstream>

#include <toml++/toml.hpp>

#include "app/app.h"
#ifndef _WIN32
#include "app/platform.h"
#endif
#include "audio/audio.h"
#include "core/log.h"
#include "gpu/backend.h"

namespace app {

namespace {

const char* kModes[] = {"fullscreen", "borderless", "windowed"};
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

// the index of the name in names, or fallback for a name this build does not know
template <size_t N>
uint32_t ParseName(const toml::table& t, const char* key, const char* const (&names)[N], uint32_t fallback) {
    std::string name = t[key].value_or(std::string());
    for (uint32_t i = 0; i < N; i++)
        if (name == names[i]) return i;
    return fallback;
}

std::filesystem::path File() { return ExeDir() / kGame.settings; }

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
    toml::table t;
    try {
        t = toml::parse_file(File().string());
    } catch (...) {
        return;
    }
    std::string mode = t["display_mode"].value_or(std::string(kModes[uint32_t(s.display_mode)]));
    for (uint32_t i = 0; i < 3; i++)
        if (mode == kModes[i]) s.display_mode = DisplayMode(i);
    s.width = t["width"].value_or(s.width);
    s.height = t["height"].value_or(s.height);
    s.render_percent = t["render_percent"].value_or(s.render_percent);
    s.fps_cap = t["fps_cap"].value_or(s.fps_cap);
    s.vsync = t["vsync"].value_or(s.vsync);
    s.aniso = t["anisotropic_filtering"].value_or(s.aniso);
    s.renderer = ParseRenderer(t, s.renderer);
#ifndef _WIN32
    s.renderer = Renderer::Vulkan;  // A settings file from Windows may name a Direct3D renderer.
#endif
    s.custom_textures = t["custom_textures"].value_or(s.custom_textures);
    s.dump_textures = t["dump_textures"].value_or(s.dump_textures);
    s.texture_dump_format = std::min(t["texture_dump_format"].value_or(s.texture_dump_format), 1u);
    s.join_ip = t["join_ip"].value_or(s.join_ip);
    s.audio_output = std::min(t["audio_output"].value_or(s.audio_output), audio::kOutputMono);
    s.aspect_ratio = Aspect(ParseName(t, "aspect_ratio", kAspectNames, uint32_t(s.aspect_ratio)));
    s.ultrawide = t["ultrawide"].value_or(s.ultrawide);
    s.hdr = HdrMode(ParseName(t, "hdr", kHdrNames, uint32_t(s.hdr)));
    s.hdr_paper_white = t["hdr_paper_white"].value_or(s.hdr_paper_white);
    s.hdr_peak = t["hdr_peak"].value_or(s.hdr_peak);
    for (const Option& o : kGame.options) {
        if (o.flag) *o.flag = t[o.key].value_or(*o.flag);
        else *o.value = t[o.key].value_or(*o.value);
    }
    if (kGame.load) kGame.load(&t);
    audio::SetOutputMode(s.audio_output);
}

namespace {

toml::table Table() {
    const Settings& s = Get();
    toml::table t{{"display_mode", kModes[uint32_t(s.display_mode)]},
                  {"width", int64_t(s.width)},
                  {"height", int64_t(s.height)},
                  {"render_percent", int64_t(s.render_percent)},
                  {"fps_cap", int64_t(s.fps_cap)},
                  {"vsync", s.vsync},
                  {"anisotropic_filtering", int64_t(s.aniso)},
                  {"renderer", kRenderers[uint32_t(s.renderer)]},
                  {"custom_textures", s.custom_textures},
                  {"dump_textures", s.dump_textures},
                  {"texture_dump_format", int64_t(s.texture_dump_format)},
                  {"join_ip", s.join_ip},
                  {"audio_output", int64_t(s.audio_output)},
                  {"aspect_ratio", kAspectNames[uint32_t(s.aspect_ratio)]},
                  {"ultrawide", s.ultrawide},
                  {"hdr", kHdrNames[uint32_t(s.hdr)]},
                  {"hdr_paper_white", int64_t(s.hdr_paper_white)},
                  {"hdr_peak", int64_t(s.hdr_peak)}};
    for (const Option& o : kGame.options) {
        if (o.flag) t.insert(o.key, *o.flag);
        else t.insert(o.key, int64_t(*o.value));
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
    f << Table() << "\n";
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

Mode Output() {
    const Settings& s = Get();
    if (s.width && s.height) return {s.width, s.height};
    return Desktop();
}

// Output for every frame: the desktop mode lookup reads the registry, so it runs again only when the resolution
// setting or the window's monitor changes
Mode CachedOutput() {
    struct Key {
        uint32_t width;
        uint32_t height;
#ifdef _WIN32
        HMONITOR monitor;
#else
        uint64_t desktop;  // the window thread keeps the size of the window's display, which changes with the display
#endif
        bool operator==(const Key&) const = default;
    };
    static std::mutex lock;
    static Key key{};
    static Mode mode{};
    const Settings& s = Get();
#ifdef _WIN32
    Key now{s.width, s.height, MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY)};
#else
    platform::Size desk = platform::DesktopSize();
    Key now{s.width, s.height, uint64_t(desk.width) << 32 | desk.height};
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
