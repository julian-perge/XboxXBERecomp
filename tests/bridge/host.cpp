#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "bridge/bridge.h"

namespace {

const uint32_t kMemoryBase = 0x10000;
const uint32_t kMemorySize = 0x10000;
const uint32_t kFlag = 0x12000;
const unsigned kHoldForFlag = 7;
const uint32_t kFrameWidth = 3, kFrameHeight = 2;

unsigned long long g_added = 0;
std::mutex g_guest;
unsigned char g_memory[kMemorySize];
bridge::PadState g_pad;
std::atomic<unsigned> g_frame_us(16667);
unsigned g_held_frames = 0, g_a_frames = 0;
std::atomic<bool> g_framing(true), g_quit(false), g_stop_on_frame(false), g_stop_on_press(false);

long Pid() {
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

std::string Status() { return "{\"host\":\"bridge test\",\"pid\":" + std::to_string(Pid()) + "}"; }

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    if (address < kMemoryBase || address + size > kMemoryBase + kMemorySize) return false;
    std::lock_guard<std::mutex> lock(g_guest);
    std::memcpy(out, g_memory + (address - kMemoryBase), size);
    return true;
}

bool NamedValue(const std::string& name, double* out) {
    if (name != "a_frames") return false;
    std::lock_guard<std::mutex> lock(g_guest);
    *out = g_a_frames;
    return true;
}

void SetPad(const bridge::PadState& pad) {
    std::lock_guard<std::mutex> lock(g_guest);
    g_pad = pad;
}

std::vector<unsigned char> Picture() {
    std::vector<unsigned char> bgra;
    for (uint32_t i = 0; i < kFrameWidth * kFrameHeight; i++) {
        unsigned char base = static_cast<unsigned char>(i * 40);
        bgra.push_back(static_cast<unsigned char>(base + 1));
        bgra.push_back(static_cast<unsigned char>(base + 2));
        bgra.push_back(static_cast<unsigned char>(base + 3));
        bgra.push_back(255);
    }
    return bgra;
}

bool PadHeld() {
    std::lock_guard<std::mutex> lock(g_guest);
    return g_pad.held;
}

// Sleep of Windows rounds up to its clock tick, by default 15.6 ms, so a frame under a millisecond waits without it:
// https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-sleep
void WaitOneFrame() {
    const std::chrono::microseconds frame(g_frame_us.load());
    if (frame >= std::chrono::milliseconds(1)) {
        std::this_thread::sleep_for(frame);
        return;
    }
    const auto end = std::chrono::steady_clock::now() + frame;
    while (std::chrono::steady_clock::now() < end) std::this_thread::yield();
}

void Frames() {
    while (!g_quit.load()) {
        WaitOneFrame();
        if ((g_stop_on_frame.load() && bridge::FrameWanted()) || (g_stop_on_press.load() && PadHeld())) bridge::Stop();
        if (!g_framing.load()) continue;
        if (bridge::FrameWanted()) bridge::DeliverFrame(Picture(), kFrameWidth, kFrameHeight);
        {
            std::lock_guard<std::mutex> lock(g_guest);
            if (g_pad.held) g_held_frames++;
            if (g_pad.analog[0] && ++g_a_frames >= kHoldForFlag) g_memory[kFlag - kMemoryBase] = 1;
        }
        bridge::OnFrame();
    }
}

void Store(uint32_t address, uint32_t value) {
    for (uint32_t i = 0; i < 4; i++) g_memory[address - kMemoryBase + i] = static_cast<unsigned char>(value >> (8 * i));
}

void Reset() {
    std::lock_guard<std::mutex> lock(g_guest);
    for (uint32_t i = 0; i < kMemorySize; i++) g_memory[i] = static_cast<unsigned char>(i);
    Store(0x14000, 0x14100);
    Store(0x14104, 0x14200);
    Store(0x14208, 42);
    Store(0x14010, 0);
    Store(0x14020, 0x30000);
    Store(0x14030, 0x14030);
    g_held_frames = 0;
    g_a_frames = 0;
}

void Poke(const std::string& args) {
    char* end = nullptr;
    unsigned long address = std::strtoul(args.c_str(), &end, 16);
    std::string hex(end + 1);
    std::lock_guard<std::mutex> lock(g_guest);
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        g_memory[address - kMemoryBase + i / 2] = static_cast<unsigned char>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
}

void Seen() {
    std::lock_guard<std::mutex> lock(g_guest);
    std::printf("held=%d buttons=%04x analog=", g_pad.held ? 1 : 0, unsigned(g_pad.buttons));
    for (int i = 0; i < 8; i++) std::printf("%02x", unsigned(g_pad.analog[i]));
    std::printf(" held_frames=%u\n", g_held_frames);
}

void Add(const std::string& text) {
    bridge::AddLogLine(text.data(), text.size());
    g_added++;
}

std::string FromHex(const std::string& hex) {
    std::string bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) bytes += char(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
    return bytes;
}

struct Way {
    std::string scene, button, to;
};

void MakeFolder(const std::string& path) {
#ifdef _WIN32
    _mkdir(path.c_str());
#else
    mkdir(path.c_str(), 0777);
#endif
}

void Copy(const std::string& from, const std::string& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary);
    out << in.rdbuf();
}

std::string PressedOnThePad(const std::string& file, unsigned long* times) {
    std::string word;
    std::getline(std::ifstream(file), word);
    size_t x = word.find('x');
    *times = x == std::string::npos ? 1 : std::strtoul(word.c_str() + x + 1, nullptr, 10);
    return word.substr(0, x);
}

void Menu(const std::string& scenes) {
    const std::string captures = std::getenv("XBE_CAPTURE_DIR"), pad = std::getenv("GAME_STEP");
    std::vector<Way> ways;
    std::ifstream file(scenes + "/ways.txt");
    for (Way way; file >> way.scene >> way.button >> way.to;) ways.push_back(way);
    std::string scene = ways.at(0).scene;
    bool was_pressed = false;
    for (unsigned number = 0;; number++) {
        unsigned long times = 0;
        const std::string button = PressedOnThePad(pad, &times);
        const bool is_pressed = !button.empty() && button != "NONE";
        for (; is_pressed && !was_pressed && times; times--)
            for (const Way& way : ways)
                if (way.scene == scene && way.button == button) {
                    scene = way.to;
                    break;
                }
        was_pressed = is_pressed;
        char name[16];
        std::snprintf(name, sizeof(name), "/%06u/", number);
        MakeFolder(captures + name);
        Copy(scenes + "/" + scene + ".txt", captures + name + "frame.txt");
        Copy(scenes + "/" + scene + ".bmp", captures + name + "final.bmp");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) return 2;
    std::ifstream script(argc == 4 ? argv[3] : "");
    std::istream& commands = argc == 4 ? script : std::cin;
    Reset();
    const bool native = std::strcmp(argv[2], "native") == 0;
    bridge::Config config = {argv[1], Status, native ? nullptr : ReadGuest, NamedValue, SetPad};
    if (std::strcmp(argv[2], "off") != 0 && !bridge::Start(config)) return 1;
    std::thread frames(Frames);
    std::printf("ready\n");
    std::fflush(stdout);
    std::string command;
    while (std::getline(commands, command) && command != "quit") {
        if (command.compare(0, 4, "add ") == 0) {
            for (unsigned long n = std::strtoul(command.c_str() + 4, nullptr, 10); n; n--)
                Add("line " + std::to_string(g_added + 1));
        } else if (command.compare(0, 5, "text ") == 0) {
            Add(FromHex(command.substr(5)));
        } else if (command == "stop") {
            bridge::Stop();
        } else if (command == "frames on" || command == "frames off") {
            g_framing = command == "frames on";
        } else if (command == "stop on frame") {
            g_stop_on_frame = true;
        } else if (command == "stop on press") {
            g_stop_on_press = true;
        } else if (command.compare(0, 9, "frame us ") == 0) {
            g_frame_us = unsigned(std::strtoul(command.c_str() + 9, nullptr, 10));
        } else if (command == "reset") {
            Reset();
        } else if (command.compare(0, 5, "poke ") == 0) {
            Poke(command.substr(5));
        } else if (command == "seen") {
            Seen();
        } else if (command.compare(0, 4, "log ") == 0) {
            std::printf("%s\n", command.c_str() + 4);
        } else if (command.compare(0, 6, "sleep ") == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::strtoul(command.c_str() + 6, nullptr, 10)));
        } else if (command.compare(0, 5, "menu ") == 0) {
            std::thread(Menu, command.substr(5)).detach();
        } else if (command.compare(0, 5, "exit ") == 0) {
            std::_Exit(std::atoi(command.c_str() + 5));
        }
        std::printf("ok\n");
        std::fflush(stdout);
    }
    if (argc == 4 && command != "quit") std::this_thread::sleep_for(std::chrono::minutes(5));
    g_quit = true;
    frames.join();
    return 0;
}
