#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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
const auto g_start = std::chrono::steady_clock::now();

const char g_made_from[] = "made from 509866399ae1623d7f363994627acf47ea60affc";

std::mutex g_guest;
std::atomic<uint32_t> g_presses(0);
std::atomic<bool> g_cursor(false), g_hangs(false);
std::atomic<std::chrono::steady_clock::rep> g_frame_given(0);
bool g_was_pressed = false;
std::string g_fault;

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

std::vector<unsigned char> Picture() {
    std::vector<unsigned char> bgra;
    for (uint32_t i = 0; i < kWidth * kHeight; i++) {
        bgra.push_back(static_cast<unsigned char>(100 + i % 100));
        bgra.push_back(static_cast<unsigned char>(100 + i / 100 % 100));
        bgra.push_back(static_cast<unsigned char>(100 + i % 60));
        bgra.push_back(255);
    }
    return bgra;
}

void WriteBmp(const fs::path& path) {
    std::vector<unsigned char> pixels = Picture();
    unsigned char head[54] = {'B', 'M'};
    auto put = [&](int at, uint32_t value) { std::memcpy(head + at, &value, 4); };
    put(2, sizeof head + uint32_t(pixels.size()));
    put(10, sizeof head);
    put(14, 40);
    put(18, kWidth);
    put(22, uint32_t(-int32_t(kHeight)));
    head[26] = 1;
    head[28] = 32;
    put(34, uint32_t(pixels.size()));
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<char*>(head), sizeof head);
    file.write(reinterpret_cast<char*>(pixels.data()), std::streamsize(pixels.size()));
}

int Draws() {
    if (g_fault != "draws-its-room-late") return kDraws;
    auto since = std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(g_frame_given);
    return g_frame_given && since > kBetweenTheLastTwoLooks ? kDraws : kDrawsOfTheCity;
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
        for (int i = 0, draws = Draws(); i < draws; i++) list << i << " draw a\n";
        list.close();
        if (std::getenv("XBE_CAPTURE_PRESENT")) WriteBmp(capture / "present.bmp");
        WriteBmp(capture / "final.bmp");
        Log("vulkan: frame captured to " + capture.string());
    }
}

void Frames() {
    for (;;) {
        std::this_thread::sleep_for(kFrame);
        if (g_hangs) continue;
        if (bridge::FrameWanted()) {
            g_frame_given = std::chrono::steady_clock::now().time_since_epoch().count();
            bridge::DeliverFrame(Picture(), kWidth, kHeight);
        }
        bridge::OnFrame();
    }
}

void Take(const std::string& command) {
    Log("overlay: panel command " + command);
    if (command == "open") g_cursor = true;
    if (command == "close") g_cursor = false;
    if (command == "quit") Leave(0);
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

int main(int count, char** words) {
    if (count == 4 && std::string(words[1]) == "until") return RunUntilTheLogSays(words[2], words[3]);
    if (const char* fault = std::getenv("STAND_IN_FAULT")) g_fault = fault;
    for (int number : {SIGTERM, SIGINT}) std::signal(number, [](int) { Leave(0); });
    std::fprintf(stderr, "%s\n", g_made_from);
    Log("Path: " + fs::current_path().string());
    Log("OS: a made-up Linux");
    Log("icon: title image 128x128");
    fs::remove(std::string(words[0]) + ".so");
    std::string panel;
    for (const char* name : {"SIMSBO_PANEL", "URBZ_PANEL"})
        if (const char* file = std::getenv(name)) panel = file;
    bridge::Config config = {"Game", Status, ReadGuest, nullptr, SetPad};
    if (!bridge::Start(config)) return 1;
    std::thread(Frames).detach();
    std::thread(Captures).detach();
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
