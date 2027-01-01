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
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <fcntl.h>
#include <sys/syslimits.h>
#endif
#ifdef _WIN32
#include <io.h>
#include <process.h>
static int Pid() { return _getpid(); }
static void Say(const std::string& text) { _write(1, text.data(), unsigned(text.size())); }
#else
#include <unistd.h>
static int Pid() { return getpid(); }
static void Say(const std::string& text) { (void)!write(1, text.data(), text.size()); }
#endif

#include "bridge/bridge.h"

namespace {

namespace fs = std::filesystem;

const uint32_t kWidth = 160, kHeight = 120;
const double kDisplayFps = 75, kUnlimitedFps = 600, kConsoleFps = 60;
const double kHudSecondsPerSecond = 120;
const double kSecondsOfADay = 86400;
const double kShotEvery = 0.8, kShotFrom = 72;
const double kNearest = 5, kZoomPerSecond = 40, kDegreesPerSecond = 120;
const double kFirstRepeatOfUrbz = 0.3, kFirstRepeatOfBustinOut = 1.2, kRepeatEvery = 0.16;
const double kTicksPerSecond = 120;
const double kHudGoesFor = 1, kMenuTakesBAfter = 1.5, kHudComesFor = 0.75;
const double kMessageMovesFor = 0.2, kTargetMovesFor = 1.5;
const double kArrivesAfter = 0.3, kLeavesAfter = 0.5, kDirectorHas = 0.5;
const double kBrakesFrom = 2, kPartLeftAtTheEnd = 0.01;
const double kSpeedLineEvery = 0.5;
const int kFramesBetweenTwoLooksAtThePanel = 15;
const auto kBetweenTwoLooksAtThePad = std::chrono::milliseconds(10);
const int kLimitsWithAMessage[] = {2, 8};
const auto g_start = std::chrono::steady_clock::now();

const char g_made_from[] = "made from 509866399ae1623d7f363994627acf47ea60affc";

enum Digital { kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kStart = 16, kBack = 32 };
enum Analog { kA, kB, kX };

struct Buttons {
    bool a, b, x, start, back;
};

struct Pad {
    bool down, right;
    int rx, ry;
};

struct World {
    double at = 0;
    int cap = 60, limits_set = 0;
    int screen = 0;
    bool message = false, menu = false;
    double hud = 6 * 3600, sound = 0;
    bool on_the_trip = false, has_destination = false;
    double trip_from = 0, destination_from = 0;
    double yaw = 100, distance = 10;
    double played_from = 0, menu_from = 0, menu_until = -kHudComesFor;
    double message_from = 0, message_until = -kMessageMovesFor;
    double held_since = 0;
    unsigned moves = 0;
    double director_until = 0;
    bool director_came = false;
    Buttons before = {};
    Pad stick = {};
};

std::mutex g_guest;
World g_world;
std::atomic<uint64_t> g_frames(0);
bool g_is_urbz = false;
std::string g_fault, g_panel;

double Uptime() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

void LogAt(double at, const std::string& line) {
    char time[32];
    std::snprintf(time, sizeof time, "[%9.3f] ", at);
    std::string text = time + line + "\n";
    Say(text);
    bridge::AddLogLine(text.data(), text.size() - 1);
}

void Log(const std::string& line) { LogAt(Uptime(), line); }

[[noreturn]] void Leave(int code) {
    Log("Exit (" + std::to_string(code) + ")");
    _exit(code);
}

double Fps(int cap) { return cap == 0 ? kUnlimitedFps : cap == 1 ? kDisplayFps : cap; }

bool IsFree(const World& w) { return !w.message && !w.menu && w.at >= w.director_until; }

bool MenuStands(const World& w) { return w.menu && (!g_is_urbz || w.at - w.menu_from >= kHudGoesFor); }

// A button that is held while the menu opens counts from the time at which the menu stands.
double HeldInTheMenu(const World& w) { return w.at - std::max(w.held_since, g_is_urbz ? w.menu_from + kHudGoesFor : w.menu_from); }

double FirstRepeat() { return g_is_urbz ? kFirstRepeatOfUrbz : kFirstRepeatOfBustinOut; }

unsigned Repeats(double held) { return held < FirstRepeat() ? 1 : 2 + unsigned((held - FirstRepeat()) / kRepeatEvery); }

// 0 hidden, 1 hiding, 2 shown, 3 showing
uint8_t HudState(const World& w) {
    if (w.menu) return MenuStands(w) ? 0 : 1;
    return w.at - w.menu_until < kHudComesFor ? 3 : 2;
}

// 0 idle, 1 opening, 2 visible, 3 hiding
uint32_t MessageState(const World& w) {
    if (w.message) return w.at - w.message_from < kMessageMovesFor ? 1 : 2;
    return w.at - w.message_until < kMessageMovesFor ? 3 : 0;
}

double PartOfTheWay(const World& w) { return w.has_destination ? std::min((w.at - w.destination_from) / kArrivesAfter, 1.0) : 0; }

// 3 drives, 5 arrives, 6 after it
uint32_t PhaseOfTheTrip(const World& w) {
    if (PartOfTheWay(w) < 1) return 3;
    return w.at - w.destination_from < kArrivesAfter + kLeavesAfter ? 5 : 6;
}

void Advance(World& w, double now) {
    double passed = now - w.at;
    if (passed <= 0) return;
    if (w.screen == 2 && !w.message && !w.menu) w.hud = std::fmod(w.hud + passed * kHudSecondsPerSecond, kSecondsOfADay);
    w.sound += passed * std::min(Fps(w.cap), kConsoleFps);
    if (IsFree(w)) {
        double turn = kDegreesPerSecond * (g_fault == "turns-with-the-frames" ? Fps(w.cap) / kConsoleFps : 1);
        w.yaw = std::min(std::max(w.yaw + passed * turn * w.stick.rx / 32768, 0.0), 360.0);
        w.distance = std::max(w.distance + passed * kZoomPerSecond * w.stick.ry / 32768, kNearest);
    }
    w.at = now;
    if (MenuStands(w) && (g_is_urbz ? w.stick.down : w.stick.right)) w.moves = Repeats(HeldInTheMenu(w));
}

uint32_t Shot(const World& w) {
    double left = kShotFrom - std::fmod(w.at - w.trip_from, kShotEvery) * kConsoleFps;
    return w.on_the_trip ? uint32_t(std::max(left, 0.0)) : 0;
}

class Memory {
public:
    template <typename T>
    void Put(uint32_t address, T value) {
        unsigned char bytes[sizeof value];
        std::memcpy(bytes, &value, sizeof value);
        for (uint32_t i = 0; i < sizeof value; i++) bytes_[address + i] = bytes[i];
    }
    bool Read(uint32_t address, uint32_t size, unsigned char* out) const {
        for (uint32_t i = 0; i < size; i++) {
            auto found = bytes_.find(address + i);
            if (found == bytes_.end()) return false;
            out[i] = found->second;
        }
        return true;
    }

private:
    std::map<uint32_t, unsigned char> bytes_;
};

void PutStates(Memory& m, const World& w) {
    m.Put<uint32_t>(0x12000, w.screen);
}

// The addresses and what stands in them: tools/states.toml and docs/frame-rate.md of
// https://github.com/julian-perge/bustinout-recomp
void PutBustinOut(Memory& m, const World& w) {
    const uint32_t hud = 0x500000, camera = 0x510000, menus = 0x520000, clock = 0x530000, sound = 0x540000, live = 0x550000, trip = 0x560000;
    m.Put<uint32_t>(0x321CF4, w.on_the_trip ? live : 0);
    m.Put<uint32_t>(live + 0x54, trip);
    m.Put<uint32_t>(trip + 0x8C, PhaseOfTheTrip(w));
    m.Put<uint32_t>(0x310D3C, w.has_destination ? 14 : 0xFFFFFFFF);
    m.Put<uint32_t>(0x3DCE94, clock);
    m.Put<uint16_t>(clock + 0x420, uint16_t(w.hud / 3600));
    m.Put<uint16_t>(clock + 0x42A, uint16_t(int(w.hud / 60) % 60));
    m.Put<uint32_t>(0x3DFDC0, sound);
    m.Put<uint32_t>(sound + 0x14, uint32_t(w.sound));
    m.Put<uint32_t>(0x321810, Shot(w));
    m.Put<float>(0x309A04, w.has_destination ? float(kBrakesFrom) : 0.0f);
    m.Put<float>(0x321824, float(1 - PartOfTheWay(w) * (1 - kPartLeftAtTheEnd)));
    m.Put<uint32_t>(0x310C54, w.screen == 2 ? hud : 0);
    m.Put<uint32_t>(hud + 0x130, camera);
    m.Put<float>(camera + 0x3A0, float(w.distance));
    m.Put<float>(camera + 0x3A4, float(w.yaw));
    m.Put<float>(0x308984, float(kNearest));
    m.Put<uint32_t>(0x310C28, menus);
    m.Put<float>(menus + 0x328, float(w.moves));
    m.Put<uint32_t>(0x322E8C, w.message || w.menu);
}

// The addresses and what stands in them: src/game/hud_state.cpp, src/game/hooks.cpp and tools/game/walks.blood of
// https://github.com/julian-perge/urbz-recomp
void PutUrbz(Memory& m, const World& w) {
    const uint32_t hud = 0x500000, camera = 0x510000, view = 0x520000, director = 0x530000, clock = 0x540000, sound = 0x550000;
    const bool plays = w.screen == 2;
    m.Put<uint32_t>(0x35A740, plays ? hud : 0);
    m.Put<uint32_t>(hud + 0xE0, MessageState(w));
    m.Put<uint8_t>(hud + 0xE5, !MenuStands(w));
    m.Put<uint8_t>(hud + 0xE6, HudState(w));
    m.Put<uint32_t>(0x2EDF60, clock);
    int second = int(w.hud);
    m.Put<uint16_t>(clock + 0x14, uint16_t(second / 3600));
    m.Put<uint64_t>(clock + 0x16, 0);
    m.Put<uint16_t>(clock + 0x1E, uint16_t(second / 60 % 60));
    m.Put<uint16_t>(clock + 0x20, uint16_t(second % 60));
    m.Put<uint32_t>(0x2EE088, sound);
    m.Put<uint32_t>(sound + 0x34, uint32_t(w.sound));
    m.Put<uint32_t>(0x35A95C, plays ? camera : 0);
    m.Put<uint32_t>(camera + 8, view);
    m.Put<float>(view + 8, float(kNearest));
    m.Put<float>(camera + 0x444, float(100 + std::min(w.at - w.played_from, kTargetMovesFor)));
    m.Put<float>(camera + 0x448, 12.5f);
    m.Put<float>(camera + 0x44C, 80.0f);
    m.Put<float>(camera + 0x450, float(w.distance));
    m.Put<float>(camera + 0x454, float(w.yaw));
    m.Put<uint32_t>(0x35A9C8, director);
    m.Put<uint32_t>(director + 0x160, w.at < w.director_until);
    double held = HeldInTheMenu(w);
    double since_the_repeat = held < FirstRepeat() ? held : std::fmod(held - FirstRepeat(), kRepeatEvery);
    m.Put<uint32_t>(0x3584DC, MenuStands(w) && w.stick.down ? uint32_t(since_the_repeat * kTicksPerSecond) : 0);
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    std::lock_guard<std::mutex> lock(g_guest);
    Advance(g_world, Uptime());
    Memory memory;
    PutStates(memory, g_world);
    if (g_is_urbz) PutUrbz(memory, g_world);
    else PutBustinOut(memory, g_world);
    return memory.Read(address, size, out);
}

void Press(World& w, const Buttons& now) {
    const Buttons& before = w.before;
    bool a = now.a && !before.a, start = now.start && !before.start;
    if (w.screen == 0 && start) {
        w.screen = 1;
    } else if (w.screen == 1 && a) {
        w.screen = 2;
        w.played_from = w.at;
    } else if (w.screen == 2) {
        if (a && w.message) {
            w.message = false;
            w.message_until = w.at;
        }
        if (start && !w.menu) {
            w.menu = true;
            w.menu_from = w.at;
        }
        const bool takes_b = MenuStands(w) && (!g_is_urbz || w.at - w.menu_from >= kMenuTakesBAfter);
        if (now.b && !before.b && takes_b) {
            w.menu = false;
            w.menu_until = w.at;
        }
        if (now.back && !before.back) {
            w.on_the_trip = true;
            w.trip_from = w.at;
        }
        if (now.x && !before.x && w.on_the_trip) {
            w.has_destination = true;
            w.destination_from = w.at;
        }
    }
    w.before = now;
}

void SetPad(const bridge::PadState& pad) {
    std::lock_guard<std::mutex> lock(g_guest);
    Advance(g_world, Uptime());
    Buttons now = {};
    if (pad.held && g_fault != "takes-no-button") now = {pad.analog[kA] != 0, pad.analog[kB] != 0, pad.analog[kX] != 0, (pad.buttons & kStart) != 0, (pad.buttons & kBack) != 0};
    Press(g_world, now);
    if (g_world.screen == 2 && g_fault == "crashes-in-the-scene" && fs::current_path().string().find("/scene") != std::string::npos) {
        static bool said = false;
        if (!said) Log("guest trap at 0x00012340");
        said = true;
    }
}

std::string LogFile() {
#ifdef __APPLE__
    char path[PATH_MAX] = {};
    return fcntl(1, F_GETPATH, path) == 0 ? path : "";
#elif defined(_WIN32)
    return fs::absolute("run.log").generic_string();
#else
    std::error_code error;
    return fs::read_symlink("/proc/self/fd/1", error).string();
#endif
}

std::string Status() {
    std::ostringstream out;
    out << "{\"game\":\"Game\",\"pid\":" << Pid() << ",\"uptime_s\":" << std::to_string(Uptime()) << ",\"frames\":" << g_frames
        << ",\"renderer\":\"Vulkan\",\"cursor\":false,\"log\":" << bridge::JsonString(LogFile()) << "}";
    return out.str();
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

void SetLimit(int cap) {
    std::lock_guard<std::mutex> lock(g_guest);
    World& w = g_world;
    Advance(w, Uptime());
    w.cap = cap;
    w.limits_set++;
    for (int number : kLimitsWithAMessage) {
        if (w.message || w.limits_set != number) continue;
        w.message = true;
        w.message_from = w.at;
    }
}

void SaveSettings(const std::string& cap, bool vsync) {
    std::ofstream("settings.toml") << "display_mode = \"windowed\"\nfps_cap = " << cap << "\nhdr = \"off\"\nheight = 960\nvsync = " << (vsync ? "true" : "false")
                                   << "\nwidth = 1280\n";
}

void Take(const std::string& command) {
    static std::string cap = "60";
    static bool vsync = true;
    Log("overlay: panel command " + command);
    if (command.rfind("fps_cap=", 0) == 0) cap = command.substr(8);
    if (command.rfind("vsync=", 0) == 0) vsync = command.substr(6) == "1";
    if (command == "save" || command == "apply") SetLimit(std::atoi(cap.c_str()));
    static int saves = 0;
    if (command == "save" && !(g_fault == "keeps-the-limit-before-the-trip" && saves++ >= 2)) SaveSettings(cap, vsync);
    if (command == "quit") Leave(0);
}

void ReadPanel() {
    static std::streamoff read = 0;
    std::ifstream file(g_panel);
    file.seekg(read);
    for (std::string command; std::getline(file, command) && !file.eof();) {
        read = file.tellg();
        Take(command);
    }
}

void Frames() {
    auto next = std::chrono::steady_clock::now();
    auto said_for = next;
    uint64_t drawn = 0;
    for (;;) {
        double fps;
        {
            std::lock_guard<std::mutex> lock(g_guest);
            fps = Fps(g_world.cap);
        }
        next = std::max(next + std::chrono::nanoseconds(int64_t(1e9 / fps)), std::chrono::steady_clock::now() - std::chrono::milliseconds(20));
        std::this_thread::sleep_until(next);
        g_frames++;
        if (bridge::FrameWanted()) bridge::DeliverFrame(Picture(), kWidth, kHeight);
        bridge::OnFrame();
        if (g_frames % kFramesBetweenTwoLooksAtThePanel == 0) ReadPanel();
        drawn++;
        const double scheduled = std::chrono::duration<double>(next - said_for).count();
        if (scheduled < kSpeedLineEvery) continue;
        char line[96];
        std::snprintf(line, sizeof line, "speed: %.3f game seconds per second at %.1f fps", 1.0, drawn / scheduled);
        said_for = next;
        drawn = 0;
        Log(line);
    }
}

bool Has(const std::string& state, const std::string& name) {
    size_t at = state.find("buttons=");
    if (at == std::string::npos) return false;
    std::string list = "," + state.substr(at + 8, state.find(' ', at) - at - 8) + ",";
    return list.find("," + name + ",") != std::string::npos;
}

int Axis(const std::string& state, const std::string& name) {
    size_t at = state.find(" " + name + "=");
    return at == std::string::npos ? 0 : std::atoi(state.c_str() + at + name.size() + 2);
}

void Hold(const std::string& state) {
    std::lock_guard<std::mutex> lock(g_guest);
    World& w = g_world;
    double now = std::round(Uptime() * 1000) / 1000;
    Advance(w, now);
    w.stick = {Has(state, "dpdown"), Has(state, "dpright"), Axis(state, "rx"), Axis(state, "ry")};
    w.held_since = now;
    if (w.stick.rx != 0 && g_is_urbz && !w.director_came) {
        w.director_came = true;
        w.director_until = now + kDirectorHas;
    }
    LogAt(now, "input: virtual pad " + state);
}

void VirtualPad() {
    const char* file = std::getenv("XBE_VIRTUAL_PAD");
    if (!file) return;
    fs::path path = fs::absolute(file);
    Log("input: virtual pad attached, states come from " + path.string());
    for (long taken = -1;;) {
        std::this_thread::sleep_for(kBetweenTwoLooksAtThePad);
        std::ifstream in(path);
        std::string state;
        if (!std::getline(in, state) || in.eof() || state.rfind("seq=", 0) != 0) continue;
        const long number = std::atol(state.c_str() + 4);
        if (number == taken) continue;
        taken = number;
        Hold(state);
    }
}

}  // namespace

int main(int count, char** words) {
    if (count > 1 && std::string(words[1]) == "sleeps")
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    if (const char* fault = std::getenv("STAND_IN_FAULT")) g_fault = fault;
    if (const char* cap = std::getenv("STAND_IN_CAP")) g_world.cap = std::atoi(cap);
    if (std::getenv("STAND_IN_PLAYS")) g_world.screen = 2;
    for (int number : {SIGTERM, SIGINT}) std::signal(number, [](int) { Leave(0); });
    std::fprintf(stderr, "%s\n", g_made_from);
    Log("Path: " + fs::current_path().string());
    Log("OS: Ubuntu 26.04.1 LTS (kernel 7.0.0 x86_64)");
    if (const char* file = std::getenv("SIMSBO_PANEL")) g_panel = file;
    if (const char* file = std::getenv("URBZ_PANEL")) {
        g_panel = file;
        g_is_urbz = true;
    }
    bridge::Config config = {"Game", Status, ReadGuest, nullptr, SetPad};
    if (!bridge::Start(config)) return 1;
    std::thread(Frames).detach();
    std::thread(VirtualPad).detach();
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
