// The start of a game with --prepare, with a stand-in for the build of the game code. SETUP_BUILD names how it ends.
#include <cstdlib>
#include <fstream>
#include <string>

#include "app/app.h"
#include "app/message.h"
#include "bridge/bridge.h"
#include "core/log.h"
#ifdef _WIN32
#include <windows.h>
#else
#include "core/host.h"
#endif

extern const char kImageSha1[] = GAME_SHA1;

namespace bridge {
void AddLogLine(const char*, size_t) {}
}  // namespace bridge

namespace app {

namespace fs = std::filesystem;

const GameInfo kGame{.title = L"Test Game", .log = "test", .releases = {{"default.xbe", RELEASE_SHA1}}};

Renderer DefaultRenderer() { return Renderer::Vulkan; }
fs::path ExeDir() { return fs::absolute(PathFromUtf8(Arguments()[0])).parent_path(); }
Settings& Get() {
    static Settings settings;
    return settings;
}
void ShowError(const char*, const std::string&) { std::abort(); }
bool Ask(const std::string&, Unattended, void*) { std::abort(); }
std::string Utf8FromWide(const std::wstring& wide) {
#ifdef _WIN32
    std::string text(wide.size() * 4, '\0');
    text.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), text.data(), int(text.size()), nullptr, nullptr)));
    return text;
#else
    return host::Utf8(wide);
#endif
}

namespace {

CodeProgress g_progress;
int g_asked = 0;

std::string Ending() {
    const char* ending = std::getenv("SETUP_BUILD");
    return ending ? ending : "ready";
}

fs::path Library() { return DataDir() / "build" / "game_code"; }

}  // namespace

std::vector<fs::path> GameCodeFolders() { return {DataDir() / "build", CacheDir() / "work", DataDir() / "logs"}; }

bool GameCodeStale(const GameFiles&) { return !fs::exists(Library()); }

void StartGameCode(const GameFiles&) {
    const std::string log = "one\ntwo\nthree\n\nfour\nfive\nerror: six\n", ending = Ending();
    g_progress = {.state = CodeState::Failed, .failure = "Compiling a.cpp failed.", .log_tail = log};
    if (ending == "full") g_progress.log_tail += "error: unable to open output file 'a.o': 'No space left on device'\n";
    if (ending == "no_space") g_progress.cause = CodeFailure::NoSpace, g_progress.failure = "It needs 1 GB.";
    if (ending == "no_compiler") g_progress.cause = CodeFailure::NoCompiler, g_progress.failure = "No compiler.";
    if (ending == "release") g_progress.cause = CodeFailure::Release, g_progress.failure = "Run this:\n\nxattr";
    if (ending == "folder") g_progress.cause = CodeFailure::Folder, g_progress.failure = "No folder.";
    if (ending != "ready" && ending != "damaged") return;
    fs::create_directories(Library().parent_path());
    std::ofstream(Library()) << ending;
    g_progress = {.state = CodeState::Ready};
}

CodeProgress GameCodeProgress() {
    if (++g_asked < 3) return {.state = CodeState::Running, .fraction = 0.5f, .stage = "Compiling", .time_left = "A while"};
    return g_progress;
}

void EndGameCode(bool) {}

bool LoadGameCode() {
    std::string content;
    std::ifstream(Library()) >> content;
    return content == "ready";
}

void DropGameCode() { fs::remove(Library()); }

}  // namespace app

int main() {
    if (!app::Preparing()) return 99;
    logx::Init((app::DataDir() / "logs").string(), "test-setup", false, false);
    return app::Prepare();
}
