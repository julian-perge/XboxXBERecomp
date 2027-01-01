#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <dxgi1_6.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bridge/bridge.h"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Pixels = std::vector<unsigned char>;

const uint32_t kPresses = 0x12000;
const int kWidth = 160, kHeight = 120, kDraws = 585, kDrawsOfTheIntro = 20;
const auto kCapture = std::chrono::milliseconds(60);
const auto kUntilTheLiftIsOver = std::chrono::milliseconds(500), kUntilTheCheckLooksAgain = std::chrono::milliseconds(1300);
const auto kUntilThePresent = std::chrono::milliseconds(20), kCompile = std::chrono::milliseconds(150), kTranslate = std::chrono::milliseconds(600);
const char g_made_from[] = "made from 509866399ae1623d7f363994627acf47ea60affc";
const char kHeader[] = "compiler/include/cpu/x86_ops.h";
const UINT kNewView = WM_APP + 1, kNewPicture = WM_APP + 2;
const auto g_start = Clock::now();

struct View {
    int width = 640, height = 360;
    std::string aspect = "auto";
    bool fills_the_display = false;
};

std::mutex g_mutex, g_panel;
std::map<std::string, std::string> g_settings;
View g_draft, g_shown;
std::string g_faults;
FILE* g_log = nullptr;
HWND g_window = nullptr;
std::atomic<uint32_t> g_presses(0);
std::atomic<bool> g_panel_is_open(false), g_panel_draws_its_rows(false);
bool g_was_pressed = false;

bool Has(const std::string& fault) { return (" " + g_faults + " ").find(" " + fault + " ") != std::string::npos; }

double Uptime() { return std::chrono::duration<double>(Clock::now() - g_start).count(); }

void Log(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::fprintf(g_log, "[%9.3f] %s\n", Uptime(), line.c_str());
    std::fflush(g_log);
}

[[noreturn]] void Leave(int code) {
    Log("Exit (" + std::to_string(code) + ")");
    ExitProcess(UINT(code));
}

std::string Setting(const std::string& key) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const std::string value = g_settings[key];
    return value.size() > 1 && value.front() == '\'' ? value.substr(1, value.size() - 2) : value;
}

bool IsDirect3D() { return Setting("renderer") == "d3d12"; }

View Shown() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_shown;
}

std::string TextOf(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

std::string Status() {
    return "{\"game\":\"Game\",\"pid\":" + std::to_string(GetCurrentProcessId()) + ",\"uptime_s\":" + std::to_string(Uptime()) + ",\"renderer\":\"" +
           (IsDirect3D() ? "Direct3D 12" : "Vulkan") + "\",\"cursor\":null}";
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    if (address != kPresses || size != 4) return false;
    const uint32_t presses = g_presses;
    std::memcpy(out, &presses, size);
    return true;
}

void SetPad(const bridge::PadState& pad) {
    bool is_pressed = pad.held && pad.buttons != 0;
    for (uint8_t value : pad.analog) is_pressed = is_pressed || (pad.held && value != 0);
    if (is_pressed && !g_was_pressed) Log("pad: press " + std::to_string(++g_presses));
    g_was_pressed = is_pressed;
    if (g_presses < 2) return;
    if (Has("leaves-in-vulkan") && !IsDirect3D()) Leave(7);
    fs::create_directories("hdd/E/UDATA");
    std::ofstream("hdd/E/UDATA/family") << "a family";
}

void AddPixel(Pixels& bgra, uint32_t i) {
    for (uint32_t value : {100 + i % 100, 100 + i / 100 % 100, 100 + i % 60, 255u}) bgra.push_back(static_cast<unsigned char>(value));
}

Pixels Picture() {
    Pixels bgra;
    for (uint32_t i = 0; i < uint32_t(kWidth * kHeight); i++) AddPixel(bgra, i);
    return bgra;
}

double Shape(const View& view) {
    const std::map<std::string, double> shapes = {{"4:3", 4.0 / 3}, {"16:9", 16.0 / 9}, {"21:9", 21.0 / 9}};
    const auto found = shapes.find(view.aspect);
    if (found != shapes.end()) return found->second;
    return view.width * 2 >= view.height * 3 ? 16.0 / 9 : 4.0 / 3;
}

Pixels Presented(const View& view) {
    const double shape = Shape(view), width = std::min(double(view.width), view.height * shape), height = width / shape;
    const long left = std::lround((view.width - width) / 2), top = std::lround((view.height - height) / 2);
    const long right = left + std::lround(width), bottom = top + std::lround(height);
    Pixels bgra;
    bgra.reserve(size_t(view.width) * size_t(view.height) * 4);
    const bool shows_panel = g_panel_is_open && !Has("hides-its-panel");
    for (long y = 0; y < view.height; y++)
        for (long x = 0; x < view.width; x++) {
            const bool is_panel = shows_panel && x > view.width / 4 && x < view.width * 3 / 4 && y > view.height / 8 && y < view.height * 7 / 8;
            if (is_panel) bgra.insert(bgra.end(), {40, 36, 34, 255});
            else if (x >= left && x < right && y >= top && y < bottom) AddPixel(bgra, uint32_t(y * view.width + x));
            else bgra.insert(bgra.end(), {0, 0, 0, 255});
        }
    return bgra;
}

BITMAPINFOHEADER Head(int width, int height) {
    BITMAPINFOHEADER head{};
    head.biSize = sizeof head;
    head.biWidth = width;
    head.biHeight = -height;
    head.biPlanes = 1;
    head.biBitCount = 32;
    return head;
}

void WriteBmp(const fs::path& path, const Pixels& pixels, int width, int height) {
    const BITMAPINFOHEADER info = Head(width, height);
    BITMAPFILEHEADER head{};
    head.bfType = 0x4D42;
    head.bfOffBits = sizeof head + sizeof info;
    head.bfSize = DWORD(head.bfOffBits + pixels.size());
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(&head), sizeof head);
    file.write(reinterpret_cast<const char*>(&info), sizeof info);
    file.write(reinterpret_cast<const char*>(pixels.data()), std::streamsize(pixels.size()));
}

bool IsOnAnHdrDisplay() {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    const HMONITOR mine = MonitorFromWindow(g_window, MONITOR_DEFAULTTONEAREST);
    bool is_hdr = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; i++, adapter->Release()) {
        IDXGIOutput* output = nullptr;
        for (UINT k = 0; adapter->EnumOutputs(k, &output) == S_OK; k++, output->Release()) {
            IDXGIOutput6* newer = nullptr;
            DXGI_OUTPUT_DESC1 about{};
            if (FAILED(output->QueryInterface(IID_PPV_ARGS(&newer)))) continue;
            if (SUCCEEDED(newer->GetDesc1(&about)) && about.Monitor == mine) is_hdr = about.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            newer->Release();
        }
    }
    factory->Release();
    return is_hdr;
}

std::string SwapChain() {
    const std::string mode = Setting("hdr");
    const bool is_hdr = IsOnAnHdrDisplay();
    if (mode == "off" || (mode == "auto" && !is_hdr)) return "d3d12: hdr = " + mode + ", swap chain SDR (B8G8R8A8), display HDR " + (is_hdr ? "on" : "off") + ": hdr is off in the settings";
    const int white = is_hdr ? std::min(std::stoi(Setting("hdr_paper_white")), std::stoi(Setting("hdr_peak"))) : 80;
    return "d3d12: hdr = " + mode + ", swap chain HDR10 (R10G10B10A2, ST.2084, BT.2020), display HDR " + (is_hdr ? "on" : "off") + ", white at " + std::to_string(white) + " nits";
}

std::string HdrRow() {
    if (!IsDirect3D()) return "HDR is off: the hdr setting needs the Direct3D 12 renderer.";
    if (Setting("hdr") == "off") return "HDR is off: hdr is off in the settings.";
    return IsOnAnHdrDisplay() ? "HDR is on: this display peaks at 800 nits." : "HDR is on: forced on, but Windows runs this display in SDR.";
}

void PlaceTheWindow() {
    const View view = Shown();
    RECT box{0, 0, view.width, view.height};
    if (view.fills_the_display) {
        MONITORINFO display{};
        display.cbSize = sizeof display;
        GetMonitorInfoW(MonitorFromWindow(g_window, MONITOR_DEFAULTTONEAREST), &display);
        SetWindowLongPtrW(g_window, GWL_STYLE, LONG_PTR(WS_POPUP | WS_VISIBLE));
        box = display.rcMonitor;
        SetWindowPos(g_window, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
        return;
    }
    SetWindowLongPtrW(g_window, GWL_STYLE, LONG_PTR(WS_OVERLAPPEDWINDOW | WS_VISIBLE));
    AdjustWindowRectExForDpi(&box, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_NOACTIVATE, GetDpiForWindow(g_window));
    SetWindowPos(g_window, nullptr, 0, 0, box.right - box.left, box.bottom - box.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_FRAMECHANGED);
}

View Inside() {
    RECT inside{};
    GetClientRect(g_window, &inside);
    View view = Shown();
    view.width = inside.right;
    view.height = inside.bottom;
    return view;
}

void Paint(HWND window) {
    PAINTSTRUCT paint;
    const HDC screen = BeginPaint(window, &paint);
    const View view = Inside();
    const Pixels pixels = Presented(view);
    BITMAPINFO info{};
    info.bmiHeader = Head(view.width, view.height);
    SetDIBitsToDevice(screen, 0, 0, DWORD(view.width), DWORD(view.height), 0, 0, 0, UINT(view.height), pixels.data(), &info, DIB_RGB_COLORS);
    EndPaint(window, &paint);
}

LRESULT CALLBACK OnMessage(HWND window, UINT message, WPARAM wide, LPARAM low) {
    switch (message) {
        case WM_CLOSE:
            if (Has("hangs-in-vulkan") && !IsDirect3D()) return 0;
            Leave(0);
        case WM_PAINT: Paint(window); return 0;
        case WM_ERASEBKGND: return 1;
        case kNewView: PlaceTheWindow(); [[fallthrough]];
        case kNewPicture: InvalidateRect(window, nullptr, FALSE); return 0;
        case WM_SETCURSOR:
            if (LOWORD(low) != HTCLIENT) break;
            SetCursor(g_panel_is_open || Has("keeps-its-cursor") ? LoadCursorA(nullptr, IDC_ARROW) : nullptr);
            return TRUE;
    }
    return DefWindowProcW(window, message, wide, low);
}

/// Another program that also wants to be above all others, over the window of the game.
[[noreturn]] void Cover(bool insists) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW kind{};
    kind.lpfnWndProc = DefWindowProcW;
    kind.hInstance = GetModuleHandleW(nullptr);
    kind.lpszClassName = L"made-up cover";
    RegisterClassW(&kind);
    const HWND game = FindWindowW(L"made-up game of the visit", nullptr);
    RECT at{};
    GetWindowRect(game, &at);
    const HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST, kind.lpszClassName, L"made-up cover", WS_POPUP, at.left + 20, at.top + 50, 60, 40, nullptr, nullptr, kind.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    for (;; Sleep(5)) {
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&message);
        if (insists && GetWindowRect(game, &at)) SetWindowPos(window, HWND_TOPMOST, at.left + 20, at.top + 50, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
    }
}

void StartTheCover() {
    wchar_t own[MAX_PATH];
    GetModuleFileNameW(nullptr, own, MAX_PATH);
    if (!CopyFileW(own, L"cover.exe", FALSE)) Leave(1);
    std::wstring line = Has("is-covered-by-a-still-window") ? L"cover.exe still-cover" : L"cover.exe cover";
    STARTUPINFOW how{};
    how.cb = sizeof how;
    PROCESS_INFORMATION cover{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &how, &cover)) Leave(1);
    CloseHandle(cover.hThread);
    CloseHandle(cover.hProcess);
}

void LetACoverComeAfterTheLift() {
    while (!(GetWindowLongPtrW(g_window, GWL_EXSTYLE) & WS_EX_TOPMOST)) Sleep(5);
    std::this_thread::sleep_for(kUntilTheLiftIsOver);
    StartTheCover();
    while (!IsWindowVisible(FindWindowW(L"made-up cover", nullptr))) Sleep(5);
    std::this_thread::sleep_for(kUntilTheCheckLooksAgain);
}

void OpenTheWindow() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW kind{};
    kind.lpfnWndProc = OnMessage;
    kind.hInstance = GetModuleHandleW(nullptr);
    kind.lpszClassName = L"made-up game of the visit";
    RegisterClassW(&kind);
    g_window = CreateWindowExW(WS_EX_NOACTIVATE, kind.lpszClassName, L"made-up game", WS_OVERLAPPEDWINDOW, 40, 40, 200, 100, nullptr, nullptr, kind.hInstance, nullptr);
    const LPARAM icon = LPARAM(LoadIconA(nullptr, IDI_APPLICATION));
    SendMessageW(g_window, WM_SETICON, ICON_SMALL, icon);
    if (!Has("has-no-big-icon")) SendMessageW(g_window, WM_SETICON, ICON_BIG, icon);
    ShowWindow(g_window, SW_SHOWNOACTIVATE);
    PlaceTheWindow();
}

void Captures() {
    const char* folder = std::getenv("XBE_CAPTURE_DIR");
    if (!folder) return;
    if (Has("is-covered-after-the-lift")) LetACoverComeAfterTheLift();
    for (int number = 1;; number++) {
        std::this_thread::sleep_for(kCapture);
        if (fs::exists(fs::path(folder) / "pause")) continue;
        char name[32];
        std::snprintf(name, sizeof name, "%06d", number);
        const fs::path capture = fs::path(folder) / name;
        fs::create_directories(capture);
        const bool is_intro = g_presses == 0;
        std::ofstream list(capture / "frame.txt");
        for (int i = 0; i < (is_intro && !Has("shows-no-intro") ? kDrawsOfTheIntro : kDraws); i++) {
            char line[80];
            std::snprintf(line, sizeof line, "%04d draw rt 03D98000 ds 03C6C000 prim 8 count 4\n", i);
            list << line;
        }
        list.close();
        WriteBmp(capture / "final.bmp", Picture(), kWidth, kHeight);
        Log(std::string(IsDirect3D() ? "d3d12" : "vulkan") + ": frame captured to " + capture.string());
        std::this_thread::sleep_for(kUntilThePresent);
        if (!std::getenv("XBE_CAPTURE_PRESENT")) continue;
        const View view = Inside();
        WriteBmp(capture / "present.bmp", Presented(view), view.width, view.height);
    }
}

void Frames() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (bridge::FrameWanted()) bridge::DeliverFrame(Picture(), kWidth, kHeight);
        bridge::OnFrame();
        std::lock_guard<std::mutex> no_command_is_taken_meanwhile(g_panel);
        if (!g_panel_draws_its_rows.exchange(false)) continue;
        Log("overlay: the HDR row says: " + HdrRow());
        Log("overlay: the settings panel draws the rows Display mode, Resolution, Aspect ratio, HDR, Paper white, Peak brightness");
    }
}

void Seconds() {
    const fs::path folder = std::getenv("XBE_CAPTURE_DIR");
    const fs::path compiled = "shadercache/made-up";
    const int shaders = Has("starts-cold") && !fs::exists(compiled) ? 11 : 0;
    if (shaders) std::ofstream(compiled) << "a shader";
    if (shaders) Log("perf: late frame 2035: guest 1095.0 ms, present 1.7 ms");
    std::string shown = "off and off";
    bool is_capped = true;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (is_capped && fs::exists(folder / "uncapped") && !Has("keeps-its-frame-limit")) {
            is_capped = false;
            Log("perf: from here the frame cap is 0 and vsync is off");
        }
        const char *state = fs::exists(folder / "no_state_dirty") ? "on" : "off", *reuse = fs::exists(folder / "no_draw_reuse") ? "on" : "off";
        const std::string now = std::string(state) + " and " + reuse;
        if (now != shown) Log(std::string("perf: from here XBE_NO_STATE_DIRTY is ") + state + " and XBE_NO_DRAW_REUSE is " + reuse);
        shown = now;
        Log("perf: 60.0 fps 16.66 ms/frame | host 3.25 (draw 2.42: assemble 0.14 bind 0.35 [check 0.08, upload 0.00] compile 0.00; clear 0.00 copy 0.00 sync 0.00 present 0.83 [swap 0.02 wait 0.00]) other 13.41");
        Log("perf: title thread per frame: recording 1.81 ms (state 1.57), waiting 0.00 ms (0.0 waits: read-back 0.00 resource 0.00 fence 0.00 flush 0.00 copy 0.00, next frame 0.00) | read-backs waited for: 0.0 lock, 0.0 NOOVERWRITE");
        Log("perf: per frame " + std::to_string(kDraws) + " draws (" + std::to_string(kDraws) + " raw) 105k verts 13.5 MB upload 0.0 overflow | " + std::to_string(shaders) + " shaders 0 psos this second, 0 stand-in draws 0 waits");
    }
}

void LoadSettings() {
    std::ifstream file("settings.toml");
    for (std::string line; std::getline(file, line);) {
        const size_t between = line.find(" = ");
        if (between == std::string::npos) continue;
        std::string value = line.substr(between + 3);
        std::replace(value.begin(), value.end(), '"', '\'');
        g_settings[line.substr(0, between)] = value;
    }
    Log("Settings:");
    for (const auto& [key, value] : g_settings) Log("  " + key + " = " + value);
    if (!Setting("width").empty()) g_draft = {std::stoi(Setting("width")), std::stoi(Setting("height")), Setting("aspect_ratio")};
    g_shown = g_draft;
}

void Take(const std::string& command) {
    std::lock_guard<std::mutex> no_row_is_drawn_meanwhile(g_panel);
    Log("overlay: panel command " + command);
    const size_t between = command.find('=');
    const std::string key = command.substr(0, between), value = between == std::string::npos ? "" : command.substr(between + 1);
    const std::string before = IsDirect3D() ? SwapChain() : "";
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (key == "aspect_ratio") g_draft.aspect = value;
        if (key == "display_mode") g_draft.fills_the_display = value == "Borderless" && !Has("keeps-its-frame");
        if (key == "resolution") std::sscanf(value.c_str(), "%dx%d", &g_draft.width, &g_draft.height);
        if (key == "hdr") g_settings["hdr"] = "'" + value + "'";
        if (key == "paper_white") g_settings["hdr_paper_white"] = value;
        if (key == "peak") g_settings["hdr_peak"] = value;
        if (key == "apply" || key == "save") g_shown = g_draft;
    }
    static std::string applied = before;
    if (key == "apply" && IsDirect3D() && SwapChain() != applied) Log(applied = SwapChain());
    if (key == "apply" || key == "save") PostMessageW(g_window, kNewView, 0, 0);
    if (key == "save") {
        g_settings["width"] = std::to_string(g_shown.width);
        g_settings["height"] = std::to_string(g_shown.height);
        g_settings["aspect_ratio"] = "'" + g_shown.aspect + "'";
        std::ofstream file("settings.toml");
        for (const auto& [name, saved] : g_settings) file << name << " = " << saved << "\n";
    }
    if (key == "quit") Leave(0);
    if (key != "open" && key != "close") return;
    g_panel_draws_its_rows = key == "open" && !g_panel_is_open;
    g_panel_is_open = key == "open";
    PostMessageW(g_window, kNewPicture, 0, 0);
}

void TakeCommands(const std::string panel) {
    std::streamoff read = 0;
    for (;; std::this_thread::sleep_for(std::chrono::milliseconds(10))) {
        std::ifstream file(panel, std::ios::binary);
        file.seekg(read);
        for (std::string command; std::getline(file, command) && !file.eof();) {
            read = file.tellg();
            Take(command);
        }
    }
}

HWND WindowOfTheBuild() {
    WNDCLASSW kind{};
    kind.lpfnWndProc = DefWindowProcW;
    kind.hInstance = GetModuleHandleW(nullptr);
    kind.lpszClassName = L"MadeUpGameCode";
    RegisterClassW(&kind);
    const HWND window = CreateWindowExW(WS_EX_NOACTIVATE, kind.lpszClassName, L"made-up build", WS_OVERLAPPEDWINDOW, 40, 40, 200, 100, nullptr, nullptr, kind.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    return window;
}

std::string Hash(const std::string& text) { return std::to_string(std::hash<std::string>()(text)); }

void BuildTheMissingCode(const fs::path& program) {
    if (!fs::exists("compiler/xbe_recomp.exe")) return;
    const std::string name = program.stem().string(), source = Hash(TextOf(kHeader)), stamp = source + " " + Hash(TextOf(program));
    const fs::path library = program.parent_path() / (name + ".dll"), stamp_file = program.parent_path() / (name + "_built.txt"), work = fs::path("compiler/work") / name / "x86_recomp";
    if (fs::exists(library) && TextOf(stamp_file) == stamp) return;
    Log("Game code: building " + library.filename().string());
    const HWND window = Has("builds-without-a-window") ? nullptr : WindowOfTheBuild();
    std::this_thread::sleep_for(kTranslate);
    fs::create_directories(work);
    std::vector<fs::path> jobs;
    for (int i = 0; i < 4; i++) {
        const std::string file = "x86_recomp." + std::to_string(i);
        std::ofstream(work / (file + ".cpp"), std::ios::binary) << "a generated source";
        if (TextOf(work / (file + ".obj")) != source) jobs.push_back(work / (file + ".obj"));
    }
    Log("Game code: compiling " + std::to_string(jobs.size()) + " files, 1 at a time");
    if (Has("leaves-in-its-build")) Leave(7);
    const bool is_the_first = !fs::exists(library);
    for (size_t done = 0; done < jobs.size(); done++) {
        std::this_thread::sleep_for(kCompile);
        if (is_the_first || done > 0 || !Has("keeps-a-stale-object")) std::ofstream(jobs[done], std::ios::binary) << source;
        Log("Game code: compiled " + std::to_string(done + 1) + " of " + std::to_string(jobs.size()) + " files");
    }
    if (jobs.empty() && Has("compiles-more-than-it-says")) std::ofstream(work / "x86_recomp.0.obj", std::ios::binary) << source;
    Log("Game code: linking");
    std::ofstream(library, std::ios::binary) << "a library";
    std::ofstream(stamp_file, std::ios::binary) << stamp;
    if (window) DestroyWindow(window);
    Log("Game code: ready, starting the game");
}

void Play(const fs::path program) {
    BuildTheMissingCode(program);
    Log("audio: stereo output, 2 device channels, XBE_MUTE");
    Log(IsDirect3D() ? "D3D12 adapter: made-up" : "Vulkan device: made-up, Vulkan 1.4");
    if (IsDirect3D()) Log(SwapChain());
    std::string panel;
    for (const char* name : {"SIMSBO_PANEL", "URBZ_PANEL"})
        if (const char* file = std::getenv(name)) panel = file;
    if (std::getenv("XBE_BRIDGE") && !bridge::Start({"Game", Status, ReadGuest, nullptr, SetPad})) Leave(1);
    std::thread(Frames).detach();
    std::thread(Captures).detach();
    if (std::getenv("XBE_PERF")) std::thread(Seconds).detach();
    if (!panel.empty()) std::thread(TakeCommands, panel).detach();
}

}  // namespace

int main(int count, char** words) {
    if (count > 1 && std::string(words[1]) == "cover") Cover(true);
    if (count > 1 && std::string(words[1]) == "still-cover") Cover(false);
    if (count > 1 && std::string(words[1]) == "stays") Sleep(INFINITE);
    if (const char* fault = std::getenv("STAND_IN_FAULT")) g_faults = fault;
    timeBeginPeriod(1);
    fs::create_directories("logs");
    g_log = std::fopen("logs/game.log", "w");
    if (!g_log) return 1;
    std::fprintf(stderr, "%s\n", g_made_from);
    Log("OS: Windows 11 Pro (a made-up game)");
    LoadSettings();
    Log("icon: title image 128x128");
    OpenTheWindow();
    if (Has("is-covered") || Has("is-covered-by-a-still-window") || (Has("is-covered-in-direct3d") && IsDirect3D())) StartTheCover();
    std::thread(Play, fs::absolute(words[0])).detach();
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
}
