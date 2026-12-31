#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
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

void Frames() {
    while (!g_quit.load()) {
        std::this_thread::sleep_for(std::chrono::microseconds(g_frame_us.load()));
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

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    Reset();
    const bool native = std::strcmp(argv[2], "native") == 0;
    bridge::Config config = {argv[1], Status, native ? nullptr : ReadGuest, NamedValue, SetPad};
    if (std::strcmp(argv[2], "off") != 0 && !bridge::Start(config)) return 1;
    std::thread frames(Frames);
    std::printf("ready\n");
    std::fflush(stdout);
    std::string command;
    while (std::getline(std::cin, command) && command != "quit") {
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
        }
        std::printf("ok\n");
        std::fflush(stdout);
    }
    g_quit = true;
    frames.join();
    return 0;
}
