#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "bridge/bridge.h"

namespace {

namespace fs = std::filesystem;

const uint32_t kPresses = 0x12000;
const uint32_t kWidth = 160, kHeight = 120;
const int kDraws = 585, kDrawsOfTheCity = 1170;
const auto kBetweenTheLastTwoLooks = std::chrono::milliseconds(700);
const auto kFrame = std::chrono::milliseconds(1);
const auto kCapture = std::chrono::milliseconds(60);
const auto kAutoIsShownAfter = std::chrono::milliseconds(300);
const auto kPerformanceEvery = std::chrono::milliseconds(200);
#ifdef __APPLE__
const char kSystem[] = "OS: macOS 27.3 (kernel 27.3.0 arm64)", kLibrary[] = ".dylib";
#else
const char kSystem[] = "OS: Ubuntu 26.04.1 LTS (kernel 7.0.0 x86_64)", kLibrary[] = ".so";
#endif
const auto kHalfAList = std::chrono::milliseconds(10);
const auto kUntilThePresent = std::chrono::milliseconds(20);
const auto kUntilTheCursorFollows = std::chrono::milliseconds(20);
const int kLateFrame = 70;
const auto g_start = std::chrono::steady_clock::now();

const char g_made_from[] = "made from 509866399ae1623d7f363994627acf47ea60affc";

std::mutex g_guest;
std::atomic<uint32_t> g_presses(0);
std::atomic<bool> g_cursor(false), g_hangs(false);
std::atomic<std::chrono::steady_clock::rep> g_frame_given(0);
bool g_was_pressed = false;
std::string g_fault;

struct View {
    int width = int(kWidth), height = int(kHeight);
    std::string aspect = "auto";
};

std::mutex g_views;
View g_draft, g_shown, g_before;
std::string g_cap = "60";
std::chrono::steady_clock::time_point g_applied;
std::map<std::string, std::string> g_settings;
std::atomic<bool> g_panel_draws_its_rows(false);

View Shown() {
    std::lock_guard<std::mutex> lock(g_views);
    bool is_late = g_shown.aspect == "auto" && g_shown.width == g_before.width && std::chrono::steady_clock::now() - g_applied < kAutoIsShownAfter;
    return is_late ? g_before : g_shown;
}

std::string NameOfTheCap() {
    std::lock_guard<std::mutex> lock(g_views);
    return g_cap == "1" ? "Your display's rate" : g_cap;
}

double Uptime() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

void Log(const std::string& line) {
    char time[32];
    std::snprintf(time, sizeof time, "[%9.3f] ", Uptime());
    std::string text = time + line + "\n";
    (void)!write(1, text.data(), text.size());
}

[[noreturn]] void Leave(int code) {
    Log("Exit (" + std::to_string(code) + ")");
    _exit(code);
}

std::string Status() {
    return "{\"game\":\"Game\",\"pid\":" + std::to_string(getpid()) + ",\"uptime_s\":" + std::to_string(Uptime()) +
           ",\"renderer\":\"Vulkan\",\"cursor\":" + (g_cursor ? "true" : "false") + "}";
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    if (address != kPresses || size != 4) return false;
    uint32_t presses = g_presses;
    std::memcpy(out, &presses, size);
    return true;
}

void SetPad(const bridge::PadState& pad) {
    std::lock_guard<std::mutex> lock(g_guest);
    bool is_pressed = pad.held && pad.buttons != 0;
    for (uint8_t value : pad.analog) is_pressed = is_pressed || (pad.held && value != 0);
    if (is_pressed && !g_was_pressed && g_fault != "takes-no-button") Log("pad: press " + std::to_string(++g_presses));
    g_was_pressed = is_pressed;
    if (g_presses < 4) return;
    if (g_fault == "ends") _exit(3);
    if (g_fault == "crashes" && !g_hangs) {
        Log("guest trap at 0x00012340");
        g_hangs = true;
    }
}

void AddPixel(std::vector<unsigned char>& bgra, uint32_t i) {
    bgra.push_back(static_cast<unsigned char>(100 + i % 100));
    bgra.push_back(static_cast<unsigned char>(100 + i / 100 % 100));
    bgra.push_back(static_cast<unsigned char>(100 + i % 60));
    bgra.push_back(255);
}

std::vector<unsigned char> Picture() {
    std::vector<unsigned char> bgra;
    for (uint32_t i = 0; i < kWidth * kHeight; i++) AddPixel(bgra, i);
    return bgra;
}

bool IsWide(const View& view) {
    if (g_fault == "stretches-4x3" || (view.aspect != "auto" && view.aspect != "4:3")) return true;
    return view.aspect == "auto" && view.width * 2 >= view.height * 3;
}

std::vector<unsigned char> Window(const View& view) {
    const double shape = IsWide(view) ? 16.0 / 9 : 4.0 / 3;
    const double width = std::min(double(view.width), view.height * shape), height = width / shape;
    const long left = std::lround((view.width - width) / 2), top = std::lround((view.height - height) / 2);
    std::vector<unsigned char> bgra;
    for (int y = 0; y < view.height; y++)
        for (int x = 0; x < view.width; x++) {
            if (x >= left && x < left + std::lround(width) && y >= top && y < top + std::lround(height)) AddPixel(bgra, uint32_t(y * view.width + x));
            else bgra.insert(bgra.end(), {0, 0, 0, 255});
        }
    return bgra;
}

void WriteBmp(const fs::path& path, const std::vector<unsigned char>& pixels, uint32_t width, uint32_t height) {
    unsigned char head[54] = {'B', 'M'};
    auto put = [&](int at, uint32_t value) { std::memcpy(head + at, &value, 4); };
    put(2, sizeof head + uint32_t(pixels.size()));
    put(10, sizeof head);
    put(14, 40);
    put(18, width);
    put(22, uint32_t(-int32_t(height)));
    head[26] = 1;
    head[28] = 32;
    put(34, uint32_t(pixels.size()));
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<char*>(head), sizeof head);
    file.write(reinterpret_cast<const char*>(pixels.data()), std::streamsize(pixels.size()));
}

int Draws() {
    if (g_fault != "draws-its-room-late") return kDraws;
    auto since = std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(g_frame_given);
    return g_frame_given && since > kBetweenTheLastTwoLooks ? kDraws : kDrawsOfTheCity;
}

// The renderer keeps the list open while it draws, and writes the clears and the vertices between the draws.
void WriteDraws(std::ofstream& list, int draws) {
    char number[8];
    std::snprintf(number, sizeof number, "%04d", 0);
    list << number << " clear rt 03D98000 ds 03C6C000 flags F3 color FF000000 z 1.000\n";
    for (int i = 1; i <= draws; i++) {
        if (i == draws / 2) {
            list.flush();
            std::this_thread::sleep_for(kHalfAList);
        }
        std::snprintf(number, sizeof number, "%04d", i);
        list << number << " draw rt 03D98000 ds 03C6C000 prim 8 count 4\n     verts\n     c-38 320 -240 1.67772e+07 0\n";
    }
}

void Captures() {
    const char* folder = std::getenv("XBE_CAPTURE_DIR");
    if (!folder) return;
    for (int number = 1;; number++) {
        std::this_thread::sleep_for(kCapture);
        if (fs::exists(fs::path(folder) / "pause")) continue;
        char name[32];
        std::snprintf(name, sizeof name, "%06d", number);
        fs::path capture = fs::path(folder) / name;
        fs::create_directories(capture);
        std::ofstream list(capture / "frame.txt");
        const View view = Shown();
        WriteDraws(list, Draws());
        WriteBmp(capture / "final.bmp", Picture(), kWidth, kHeight);
        list.close();
        Log("vulkan: frame captured to " + capture.string());
        std::this_thread::sleep_for(kUntilThePresent);
        if (std::getenv("XBE_CAPTURE_PRESENT")) WriteBmp(capture / "present.bmp", Window(view), uint32_t(view.width), uint32_t(view.height));
    }
}

void Frames() {
    for (int number = 1;; number++) {
        std::this_thread::sleep_for(kFrame);
        if (g_hangs) continue;
        if (number == kLateFrame && std::getenv("XBE_PERF")) {
            Log("perf: late frame " + std::to_string(number) + ": guest 46.5 ms, present 0.0 ms");
            Log("perf: per frame 585 draws (585 raw) 30k verts 3.0 MB upload 0.0 overflow | 3 shaders 5 psos this second, 0 stand-in draws 0 waits");
        }
        if (bridge::FrameWanted()) {
            g_frame_given = std::chrono::steady_clock::now().time_since_epoch().count();
            bridge::DeliverFrame(Picture(), kWidth, kHeight);
        }
        bridge::OnFrame();
        if (g_panel_draws_its_rows.exchange(false)) {
            Log("overlay: the Frame rate cap row says: " + NameOfTheCap());
            Log("overlay: the settings panel draws the rows Display mode, Resolution, Aspect ratio, Ultrawide, Vertical sync, Frame rate cap");
        }
    }
}

void Performance() {
    for (;;) {
        std::this_thread::sleep_for(kPerformanceEvery);
        Log("perf: per frame 289 draws (289 raw) 40k verts 2.0 MB upload 0.0 overflow | 0 shaders 0 psos this second, 0 stand-in draws 0 waits");
    }
}

void LoadSettings() {
    std::ifstream file("settings.toml");
    Log("Settings:");
    for (std::string line; std::getline(file, line);) {
        size_t between = line.find(" = ");
        if (between == std::string::npos) continue;
        std::string value = line.substr(between + 3);
        std::replace(value.begin(), value.end(), '"', '\'');
        g_settings[line.substr(0, between)] = value;
    }
    for (const auto& [key, value] : g_settings) Log("  " + key + " = " + value);
    if (g_settings["hdr"] == "'on'") Log("vulkan: hdr = on has no effect: HDR output is on Windows only");
    if (!g_settings["width"].empty()) g_draft = {std::stoi(g_settings["width"]), std::stoi(g_settings["height"]), "auto"};
    std::string aspect = g_settings["aspect_ratio"];
    if (aspect.size() > 2) g_draft.aspect = aspect.substr(1, aspect.size() - 2);
    g_shown = g_draft;
}

void Apply() {
    std::lock_guard<std::mutex> lock(g_views);
    g_before = g_shown;
    g_shown = g_draft;
    g_applied = std::chrono::steady_clock::now();
}

void Save() {
    g_settings["width"] = std::to_string(g_draft.width);
    g_settings["height"] = std::to_string(g_draft.height);
    g_settings["aspect_ratio"] = "'" + g_draft.aspect + "'";
    g_settings["fps_cap"] = g_cap;
    std::ofstream file("settings.toml");
    for (const auto& [key, value] : g_settings)
        if (!value.empty()) file << key << " = " << value << "\n";
}

void Take(const std::string& command) {
    static bool is_open = false;
    Log("overlay: panel command " + command);
    std::string value = command.substr(command.find('=') + 1);
    if (command == "open" && !is_open) g_panel_draws_its_rows = true;
    if (command.rfind("aspect_ratio=", 0) == 0) g_draft.aspect = value;
    if (command.rfind("ultrawide=", 0) == 0) g_settings["ultrawide"] = value == "1" ? "true" : "false";
    if (command.rfind("resolution=", 0) == 0) std::sscanf(value.c_str(), "%dx%d", &g_draft.width, &g_draft.height);
    if (command.rfind("fps_cap=", 0) == 0) {
        std::lock_guard<std::mutex> lock(g_views);
        g_cap = value;
    }
    if (command == "apply" || command == "save") Apply();
    if (command == "save") Save();
    if (command == "quit") Leave(0);
    if (command != "open" && command != "close") return;
    is_open = command == "open";
    std::this_thread::sleep_for(kUntilTheCursorFollows);
    g_cursor = is_open;
}

int RunUntilTheLogSays(const char* log, const std::string& text) {
    for (;;) {
        std::ifstream file(log);
        for (std::string line; std::getline(file, line);)
            if (line.find(text) != std::string::npos) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

}  // namespace

int BuildTheCode(const std::string& program, const std::string& game) {
    if (!fs::exists(game + "/default.xbe") || !fs::exists("compiler/xbe_recomp")) return 3;
    std::puts("progress 0.500 Compiling the game's code, file 1 of 2");
    if (g_fault == "a-full-drive") {
        std::puts("The drive of the game is full. Free 1 GB, then set the game up again.");
        return 5;
    }
    if (g_fault != "builds-nothing") std::ofstream(program + kLibrary) << "a library";
    std::puts("progress 1.000 Ready to play");
    return 0;
}

int main(int count, char** words) {
    if (count == 4 && std::string(words[1]) == "until") return RunUntilTheLogSays(words[2], words[3]);
    if (const char* fault = std::getenv("STAND_IN_FAULT")) g_fault = fault;
    const std::string kGame = "--game=";
    if (count == 3 && std::string(words[1]) == "--prepare" && std::string(words[2]).rfind(kGame, 0) == 0) return BuildTheCode(words[0], words[2] + kGame.size());
    for (int number : {SIGTERM, SIGINT}) std::signal(number, [](int) { Leave(0); });
    std::fprintf(stderr, "%s\n", g_made_from);
    Log("Path: " + fs::current_path().string());
    Log(kSystem);
    LoadSettings();
    if (std::getenv("XBE_STATE_VERIFY")) Log("render thread: XBE_STATE_VERIFY, all draw state compared on every command, a change that no mark covered is logged");
    Log("icon: title image 128x128");
    fs::remove(std::string(words[0]) + kLibrary);
    std::string panel;
    for (const char* name : {"SIMSBO_PANEL", "URBZ_PANEL"})
        if (const char* file = std::getenv(name)) panel = file;
    bridge::Config config = {"Game", Status, ReadGuest, nullptr, SetPad};
    if (!bridge::Start(config)) return 1;
    std::thread(Frames).detach();
    std::thread(Captures).detach();
    if (std::getenv("XBE_PERF")) std::thread(Performance).detach();
    std::streamoff read = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::ifstream file(panel);
        file.seekg(read);
        for (std::string command; std::getline(file, command) && !file.eof();) {
            read = file.tellg();
            Take(command);
        }
    }
}
