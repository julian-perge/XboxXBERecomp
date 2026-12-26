// What a launcher tells the game on its command line and in its environment, and the setup step that it runs without a
// window: --prepare checks the disc of --game, builds the game code and exits.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <pwd.h>
#include <unistd.h>

#include "core/host.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <thread>

#include "app/app.h"
#include "app/message.h"
#include "core/log.h"
#include "image_symbols.h"
#include "kernel/disc.h"

namespace app {

namespace fs = std::filesystem;

const std::vector<std::string>& Arguments() {
    static const std::vector<std::string> args = [] {
#ifdef _WIN32
        std::vector<std::string> list;
        int count = 0;
        if (wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
            for (int i = 0; i < count; i++) list.push_back(Utf8FromWide(wide[i]));
            LocalFree(wide);
        }
        return list;
#else
        return host::CommandLine();
#endif
    }();
    return args;
}

std::optional<std::string> ArgumentValue(const std::string& name) {
    const std::vector<std::string>& args = Arguments();
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == name) return i + 1 < args.size() ? args[i + 1] : std::string();
        if (args[i].rfind(name + "=", 0) == 0) return args[i].substr(name.size() + 1);
    }
    return std::nullopt;
}

fs::path AppContents() {
    fs::path contents = ExeDir().parent_path();
    bool app = ExeDir().filename() == "MacOS" && contents.filename() == "Contents" &&
               contents.parent_path().extension() == ".app";
    return app ? contents : fs::path();
}

namespace {

// the data folder, empty when it is beside the executable
const fs::path& OwnDataDir() {
    static const fs::path dir = [] {
        fs::path given = PathFromUtf8(ArgumentValue("--data").value_or(std::string()));
#ifdef _WIN32
        if (const wchar_t* v = _wgetenv(L"RECOMPLAUNCHER_DATA"); given.empty() && v) given = v;
#else
        if (const char* v = std::getenv("RECOMPLAUNCHER_DATA"); given.empty() && v) given = v;
#endif
#ifdef __APPLE__
        if (given.empty() && !AppContents().empty()) {
            const char* home = std::getenv("HOME");
            given = home ? home : getpwuid(getuid())->pw_dir;
            given /= fs::path("Library/Application Support") / fs::path(host::ExePath()).filename();
        }
#endif
        std::error_code ec;
        return given.empty() ? given : fs::absolute(given, ec).lexically_normal();
    }();
    return dir;
}

}  // namespace

bool HasDataDir() { return !OwnDataDir().empty(); }
fs::path DataDir() { return HasDataDir() ? OwnDataDir() : ExeDir(); }
fs::path CacheDir() { return HasDataDir() ? OwnDataDir() / "cache" : ExeDir(); }

const std::optional<fs::path>& GivenDisc() {
    static const std::optional<fs::path> disc = [] {
        std::optional<std::string> value = ArgumentValue("--game");
        return value ? std::optional<fs::path>(PathFromUtf8(*value)) : std::nullopt;
    }();
    return disc;
}

bool Preparing() {
    static const bool on = std::find(Arguments().begin(), Arguments().end(), "--prepare") != Arguments().end();
    return on;
}

namespace {

// what the launcher's manifest explains to the player, so a number keeps its meaning
enum class SetupExit { Done = 0, WrongDisc = 2, NoCompiler = 3, Release = 4, NoSpace = 5, Folder = 6, Build = 7, Load = 8 };

constexpr char kDriveFull[] = "The drive of the game is full. Free 1 GB, then set the game up again.";

// Each line goes out at once and whole. On Windows the program has no console, so its C runtime may have no stdout,
// but the pipe of the launcher is there.
void Say(std::string line) {
    LOGR("setup: %s", line.c_str());
    line += "\n";
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), DWORD(line.size()), &written, nullptr);
#else
    (void)!write(STDOUT_FILENO, line.data(), line.size());
#endif
}

void SayProgress(float fraction, const std::string& text) {
    char number[16];
    std::snprintf(number, sizeof(number), "%.3f", fraction);
    Say(std::string("progress ") + number + " " + text);
}

SetupExit Refuse(const std::string& why) {
    Say("wrong-input game " + why);
    return SetupExit::WrongDisc;
}

// not a file that Finder or the Explorer of Windows puts into a folder
bool OfTheDisc(const fs::directory_entry& entry) {
    std::string name = Utf8Path(entry.path().filename());
    return !name.starts_with(".") && name != "desktop.ini" && name != "Thumbs.db";
}

// what is wrong with the disc, empty when nothing is
std::string DiscProblem(const DiscCheck& check) {
    std::string game = Utf8FromWide(kGame.title);
    std::error_code ec;
    switch (check.state) {
        case DiscState::Missing:
            return check.path.empty() ? "No disc was chosen. Choose the Xbox disc of " + game + "."
                                      : "The disc is not there any more: " + Utf8Path(check.path);
        case DiscState::NotADisc:
            return "This file is no Xbox disc image. Choose the disc image (.iso) of " + game + ".";
        case DiscState::NoXbe:
            return check.why + " Choose the Xbox disc of " + game + ".";
        case DiscState::OtherRelease:
            // some discs, such as Bustin' Out, have no title in their xbe
            return (check.title.empty() ? "This is another Xbox disc" : "This disc is \"" + check.title + "\"") +
                   ", not the release that this game was made from. Choose the disc of " + game + " for the original Xbox.";
        case DiscState::Ready:
            break;
    }
    if (!check.image && std::count_if(fs::directory_iterator(check.path, ec), fs::directory_iterator(), OfTheDisc) < 2)
        return std::string("This folder has only ") + IMAGE_XBE + ". Choose the folder with all files of the disc.";
    return {};
}

bool CanWrite(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path probe = dir / ".write_test";
    bool ok = bool(std::ofstream(probe) << "1" << std::flush);
    fs::remove(probe, ec);
    return ok;
}

// A compiler that ran out of space has deleted its unfinished file again, so a full drive has a little space left.
bool DriveFull() {
    std::error_code ec;
    fs::path at = DataDir();  // on a full drive the folder itself may not be there
    while (!fs::exists(at, ec) && at.has_relative_path()) at = at.parent_path();
    fs::space_info space = fs::space(at, ec);
    return !ec && space.available < (64u << 20);
}

SetupExit ExitFor(CodeFailure cause) {
    switch (cause) {
        case CodeFailure::NoSpace: return SetupExit::NoSpace;
        case CodeFailure::NoCompiler: return SetupExit::NoCompiler;
        case CodeFailure::Release: return SetupExit::Release;
        case CodeFailure::Folder: return SetupExit::Folder;
        case CodeFailure::Build: break;
    }
    return SetupExit::Build;
}

// The launcher shows the player the last lines, so the reason is the last one, and only a failed build has a few lines
// of the compiler's log before it.
SetupExit Fail(const CodeProgress& p) {
    if (p.cause == CodeFailure::Build) {
        if (DriveFull() || p.log_tail.find("o space left on device") != std::string::npos) {
            Say(kDriveFull);
            return SetupExit::NoSpace;
        }
        constexpr size_t kLogLines = 5;
        std::vector<std::string> lines;
        std::istringstream log(p.log_tail);
        for (std::string line; std::getline(log, line);)
            if (!line.empty()) lines.push_back(line);
        for (size_t i = lines.size() - std::min(lines.size(), kLogLines); i < lines.size(); i++) Say(lines[i]);
    }
    std::string reason = p.failure;
    for (size_t at; (at = reason.find("\n\n")) != std::string::npos;) reason.replace(at, 2, " ");
    Say(reason);
    return ExitFor(p.cause);
}

CodeProgress BuildAndReport(const GameFiles& game) {
    using clock = std::chrono::steady_clock;
    StartGameCode(game);
    std::string said;
    clock::time_point at{};
    CodeProgress p = GameCodeProgress();
    for (; p.state == CodeState::Running; p = GameCodeProgress()) {
        std::string text = p.stage;
        if (!p.time_left.empty()) text += ". " + p.time_left;
        // the launcher takes an hour without a line as a step that is stuck
        if (text != said || clock::now() - at > std::chrono::seconds(30)) {
            SayProgress(0.98f * p.fraction, text);  // at 1 the compilers are done and the link is not
            said = text;
            at = clock::now();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EndGameCode(false);
    return p;
}

SetupExit SetUp() {
    DiscCheck check = CheckDisc(GivenDisc().value_or(fs::path()));
    if (std::string problem = DiscProblem(check); !problem.empty()) return Refuse(problem);
    GameFiles game;
    if (!OpenGame(check.path, game)) return Refuse("The disc cannot be read. Copy it again, or choose another copy.");
    if (const kernel::Disc* disc = kernel::MountedDisc(); disc && !disc->Whole())
        return Refuse("This disc image is cut short. Copy it again, or choose another copy.");
    bool stale = GameCodeStale(game);
    if (!stale && LoadGameCode()) {
        SayProgress(1.0f, "Already built");
        return SetupExit::Done;
    }
    std::vector<fs::path> folders = GameCodeFolders();
    folders.insert(folders.begin(), DataDir());
    if (auto it = std::find_if_not(folders.begin(), folders.end(), CanWrite); it != folders.end()) {
        bool full = DriveFull();
        Say(full ? kDriveFull : "The game cannot write to its folder: " + Utf8Path(*it));
        return full ? SetupExit::NoSpace : SetupExit::Folder;
    }
    if (!stale) DropGameCode();  // its stamp is right, but the library is damaged
    CodeProgress p = BuildAndReport(game);
    if (p.state != CodeState::Ready) return Fail(p);
    if (!LoadGameCode()) {
        Say("The game's code was built but does not load. The log is " + logx::Path());
        return SetupExit::Load;
    }
    SayProgress(1.0f, "Ready to play");
    return SetupExit::Done;
}

}  // namespace

int Prepare() {
#ifdef _WIN32
    // no dialog about a crash or a missing DLL, here or in the programs of the build, which inherit this
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
    return int(SetUp());
}

}  // namespace app
