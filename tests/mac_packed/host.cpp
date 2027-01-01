// A made-up game in a macOS app: it builds its code on the first start, and its launcher runs a script. It never reads an XBE.#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <dlfcn.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace {

const unsigned char kOnePixel[58] = {'B', 'M', 58, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 32, 0, 0, 0, 0, 0, 4, 0, 0, 0,
                                     0,   0,   0,  0, 0, 0, 0, 0, 0, 0, 0,  0, 0, 0, 0,  0, 90, 120, 150, 255};
const auto g_start = std::chrono::steady_clock::now();
std::string g_fault;
const char g_made_from[] = "made from 509866399ae1623d7f363994627acf47ea60affc";

void Log(const std::string& line) {
    std::printf("[%9.3f] %s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(), line.c_str());
    std::fflush(stdout);
}

std::string Variable(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

bool HasCode(const fs::path& data) { return fs::exists(data / "build/Game.dylib") && g_fault != "builds-again"; }

fs::path FileOfTheAppOrItsCopyOutside(const fs::path& contents, const fs::path& data, const char* file) {
    if (g_fault != "outside-the-app") return contents / file;
    const fs::path copy = data / fs::path(file).filename();
    fs::copy_file(contents / file, copy, fs::copy_options::overwrite_existing);
    return copy;
}

int CompileUntilTheCheckHasLooked() {
    const std::string looks = Variable("STAND_IN_LOOKS");
    std::ofstream(looks + ".compiler") << getpid();
    for (int i = 0; i < 1000 && !fs::exists(looks + ".looked"); i++) usleep(10000);
    return 0;
}

void RunCompiler(const std::string& clang) {
    char name[] = "clang";
    char* const words[] = {name, nullptr};
    pid_t child = 0;
    int status = 0;
    if (posix_spawn(&child, clang.c_str(), nullptr, nullptr, words, environ) != 0 || waitpid(child, &status, 0) != child || status != 0) Log("Game code: " + clang + " does not run");
}

void BuildCode(const fs::path& contents, const fs::path& data) {
    Log("Game code: compiling 2 files, 1 at a time");
    RunCompiler(FileOfTheAppOrItsCopyOutside(contents, data, "Resources/compiler/clang"));
    fs::create_directories(data / "build");
    std::ofstream(data / "build/Game.dylib") << "a library";
    std::ofstream(data / "build/Game_built.txt") << "a stamp";
    Log("Game code: compiled 1 of 2 files");
    Log("Game code: ready, starting the game");
}

void RunScript(const std::string& file) {
    std::ifstream script(file);
    const std::string expect = "expect ", disc = "disc ", shot = "shot ";
    int failures = 0;
    for (std::string line; std::getline(script, line);) {
        Log("launcher-script: " + line);
        bool fails = line == expect + g_fault || (line.rfind(disc, 0) == 0 && !fs::exists(line.substr(disc.size()) + "/default.xbe"));
        if (line.rfind(expect, 0) == 0 || fails) Log("launcher-script: " + std::string(fails ? "FAIL " : "PASS ") + line);
        failures += fails;
        if (line.rfind(shot, 0) == 0) std::ofstream(fs::path(Variable("XBE_LAUNCHER_SHOTS")) / (line.substr(shot.size()) + ".bmp")).write(reinterpret_cast<const char*>(kOnePixel), sizeof kOnePixel);
    }
    Log("launcher-script: finished with " + std::to_string(failures) + " failures");
}

}  // namespace

int main(int count, char** words) {
    const bool is_the_compiler_of_the_app = std::string(words[0]) == "clang";
    if (is_the_compiler_of_the_app) return CompileUntilTheCheckHasLooked();
    for (int number : {SIGTERM, SIGINT}) std::signal(number, [](int) { _exit(0); });
    g_fault = Variable("STAND_IN_FAULT");
    const fs::path data = Variable("RECOMPLAUNCHER_DATA");
    const fs::path contents = fs::path(words[0]).parent_path().parent_path();
    Log("OS: macOS 27.3 (kernel 27.3.0 arm64)");
    Log(g_made_from);
    Log("options of recomplauncher.json: --game --prepare");
    for (const char* folder : {"/Library/Developer", "/usr/local"}) {
        std::error_code error;
        fs::directory_iterator names(folder, error);
        Log(std::string(error ? "cannot read " : "can read ") + folder);
    }
    const std::vector<std::string> all(words + 1, words + count);
    if (all.size() == 2 && all[0] == "--launcher-script") {
        Log("launcher: open, 1280x720, metal renderer, script mode");
        RunScript(all[1]);
        if (!HasCode(data)) {
            Log("launcher: the game code is built first");
            BuildCode(contents, data);
        }
        Log("launcher: PLAY");
    } else if (!HasCode(data)) {
        BuildCode(contents, data);
    }
    if (!dlopen(FileOfTheAppOrItsCopyOutside(contents, data, "Frameworks/libMoltenVK.dylib").c_str(), RTLD_NOW)) Log(std::string("Vulkan: ") + dlerror());
    if (g_fault == "writes-into-the-app") std::ofstream(contents / "Resources/of_the_game.txt") << "a file";
    Log("Vulkan device: Made Up, Vulkan 1.3");
    for (;;) pause();
}
