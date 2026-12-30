// The recompiled game code is built on the player's machine on macOS and Linux too, so a release carries none of it.
// This is app/game_code.cpp for the SDL hosts, step for step: xbe_recomp translates each xbe of GameInfo::images to
// C++, clang compiles that and links it into <exe>.dylib or <exe>.so beside the executables, all from the compiler
// folder. The first start does this behind a progress window. Finished objects are kept, so a closed window or a crash
// loses only the files in progress and the next start carries on. On Linux clang and ld.lld are in the compiler
// folder, and in a macOS app too. Outside an app on macOS they are Apple's Command Line Tools, which the first start
// asks macOS to install when they are missing.
#include <SDL3/SDL.h>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/xattr.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <string_view>
#include <thread>

#include <imgui.h>
#include <backends/imgui_impl_sdlrenderer3.h>
#include <toml++/toml.hpp>

#include "app/app.h"
#include "app/game_code_stamp.h"
#include "app/message.h"
#include "core/diag.h"
#include "core/host.h"
#include "core/input.h"
#include "core/log.h"
#include "image_symbols.h"
#include "kernel/disc.h"
#include "xbe/xbe.h"

extern const char kImageSha1[];  // the xbe build.sh recompiled into this executable, written by CMake
extern char** environ;

namespace dispatch {
bool Load(const std::filesystem::path& library);  // cpu/dispatch.cpp
}

namespace app {

namespace {

namespace fs = std::filesystem;

// an executable and the xbe recompiled into it, from GameInfo::images, with the config that names that xbe
struct Image {
    std::string exe;
    std::string xbe;
    fs::path config;
};

#ifdef __APPLE__
constexpr char kLibrarySuffix[] = ".dylib";
#else
constexpr char kLibrarySuffix[] = ".so";
#endif
constexpr uint64_t kJobMemory = 512ull << 20;  // a compiler's peak on the biggest file is about half of this
constexpr uint64_t kDiskNeeded = 1ull << 30;    // both images' sources, objects and libraries, with room to spare

// the window's colours
constexpr ImU32 kBackground = IM_COL32(10, 11, 10, 255);
constexpr ImU32 kText = IM_COL32(227, 232, 219, 255);
constexpr ImU32 kDim = IM_COL32(145, 153, 138, 255);
constexpr ImU32 kBarEmpty = IM_COL32(28, 33, 26, 255);
constexpr ImU32 kBarFull = IM_COL32(145, 158, 130, 255);

enum class Stage { Tools, Translating, Compiling, Linking, Ready };

// written by the build thread, read by the window
struct Progress {
    std::atomic<Stage> stage{Stage::Translating};
    std::atomic<uint64_t> bytes_done{0};
    std::atomic<uint64_t> bytes_total{0};
    std::atomic<uint32_t> files_done{0};
    std::atomic<uint32_t> files_total{0};
    std::atomic<uint32_t> first_wave{1};  // files compiled before the time left is worth showing
    std::atomic<int64_t> compile_start{0};  // steady clock ms
    std::atomic<bool> cancel{false};
};

Progress g_progress;
struct Failure {
    std::string text;
    CodeFailure cause = CodeFailure::Build;
};
Failure g_failure;      // the step that failed, written by the build thread before it ends
bool g_start = false;   // the player picked Start once the game was ready
bool g_delete_compiler = false;  // ticked on the ready page
uint64_t g_compiler_bytes = 0;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

fs::path CompilerDir() {
    fs::path contents = AppContents();
    return contents.empty() ? ExeDir() / "compiler" : contents / "Resources" / "compiler";
}

uint32_t EntryOf(const std::vector<uint8_t>& xbe) {
    xbe::Image image;
    std::string error;
    return image.Parse(xbe, error) ? image.entry : 0;
}

// the config in compiler/config whose [xbe] path is this xbe; an included one has no path. Releases of one xbe each
// have a config, told apart by the entry point xbe_symbols wrote into it.
fs::path ConfigFor(const std::string& xbe, const std::vector<uint8_t>& data = {}) {
    uint32_t entry = data.empty() ? 0 : EntryOf(data);
    fs::path first;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(CompilerDir() / "config", ec)) {
        try {
            toml::table t = toml::parse_file(e.path().string());
            if (fs::path(t["xbe"]["path"].value_or(std::string())).filename() != xbe) continue;
            if (entry && t["xbe"]["entry"].value_or(int64_t(0)) == entry) return e.path();
            if (first.empty()) first = e.path();
        } catch (const toml::parse_error&) {
        }
    }
    return first;
}

std::vector<Image> Images() {
    std::vector<Image> images;
    for (auto& [xbe, exe] : kGame.images) images.push_back({exe, xbe, ConfigFor(xbe)});
    return images;
}

// The finished library goes beside the executable, or to the folder build of a data folder.
fs::path CodeDir() { return HasDataDir() ? DataDir() / "build" : ExeDir(); }
fs::path WorkRoot() { return (HasDataDir() ? CacheDir() : CompilerDir()) / "work"; }
fs::path WorkDir(const Image& image) { return WorkRoot() / image.exe; }
fs::path CodeLibrary(const Image& image) { return CodeDir() / (image.exe + kLibrarySuffix); }
// beside the library, so deleting the compiler folder keeps it
fs::path StampFile(const Image& image) { return CodeDir() / (image.exe + "_built.txt"); }
// cpu/x86_binding.h: the library's end of what it shares with this executable, written when the executable was built
fs::path HostSource(const Image& image) { return CompilerDir() / (image.exe + "_host.cpp"); }
fs::path CompileLog() { return DataDir() / "logs" / "compile.log"; }

// the bytes of a file, none when it cannot be read
std::vector<uint8_t> ReadFile(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

// keeps the failed step for the message the player sees; false, to return
bool RecordFailure(const std::string& what, CodeFailure cause = CodeFailure::Build) {
    g_failure = {what, cause};
    LOGE("Game code: %s", what.c_str());
    return false;
}

// how a message to the player ends: the setup step does not start the game
std::string ThenAgain() { return Preparing() ? "then set the game up again" : "then start the game"; }

// what compiles and links the game code on this machine
struct Toolchain {
    fs::path clang;                 // empty when the machine has none
    std::vector<std::string> link;  // arguments of the link that only this machine knows
    std::vector<std::string> env;   // NAME=value for the processes of the build
};

#ifdef __APPLE__
// An app brings clang, its linker and a stub of libSystem, which every library must name. What the game code calls
// resolves against the C and C++ libraries that the executable has loaded.
Toolchain AppToolchain() {
    fs::path clang = CompilerDir() / "clang", linker = CompilerDir() / "ld64.lld", system = CompilerDir() / "libSystem.tbd";
    std::error_code ec;
    if (!fs::exists(clang, ec) || !fs::exists(linker, ec) || !fs::exists(system, ec)) return {};
    return {clang, {"-nostdlib", "-Wl,-undefined,dynamic_lookup", "--ld-path=" + linker.string(), system.string()}, {}};
}

// Outside an app: Apple's Command Line Tools, else the Xcode that xcode-select names. The compile reads no header of
// the SDK, and the link needs its libSystem. DEVELOPER_DIR keeps a selected Xcode's linker away from the SDK of another
// install. XBE_DEVELOPER_DIR is a test switch: only that folder is searched, so a test can show a Mac without the tools.
Toolchain FindToolchain() {
    if (!AppContents().empty()) return AppToolchain();
    std::vector<fs::path> dirs;
    std::error_code ec;
    if (const char* only = std::getenv("XBE_DEVELOPER_DIR")) {
        dirs.push_back(only);
    } else {
        dirs.push_back("/Library/Developer/CommandLineTools");
        fs::path selected = fs::read_symlink("/var/db/xcode_select_link", ec);  // what xcode-select -p prints
        if (!ec) dirs.push_back(selected);
        dirs.push_back("/Applications/Xcode.app/Contents/Developer");
    }
    constexpr std::pair<const char*, const char*> kLayouts[] = {
        {"usr/bin/clang++", "SDKs/MacOSX.sdk"},
        {"Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++", "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"}};
    // the linker too: an install that is still running has the compiler before it has the rest
    for (const fs::path& dir : dirs)
        for (auto [clang, sdk] : kLayouts)
            if (fs::exists(dir / clang, ec) && fs::exists((dir / clang).parent_path() / "ld", ec) &&
                fs::exists(dir / sdk / "usr/lib/libSystem.tbd", ec))
                return {dir / clang, {"-isysroot", (dir / sdk).string()}, {"DEVELOPER_DIR=" + dir.string()}};
    return {};
}
#else
Toolchain FindToolchain() {
    std::error_code ec;
    fs::path clang = CompilerDir() / "clang";
    if (!fs::exists(clang, ec) || !fs::exists(CompilerDir() / "ld.lld", ec)) return {};
    return {clang, {}, {}};
}
#endif

// Names the compiler by its file, without starting it. Empty when this machine cannot build: no compiler, or the
// compiler folder is deleted.
std::string ToolchainId() {
    std::error_code ec;
    Toolchain tools = FindToolchain();
    if (tools.clang.empty() || !fs::exists(CompilerDir() / "xbe_recomp", ec)) return {};
    uint64_t size = fs::file_size(tools.clang, ec);
#ifdef __APPLE__
    if (AppContents().empty()) {
        int64_t time = fs::last_write_time(tools.clang, ec).time_since_epoch().count();
        return tools.clang.string() + " " + std::to_string(size) + " " + std::to_string(time);
    }
#endif
    // the compiler folder's own clang, by its size alone: a copy of the game's folder has another path and other times
    return "clang " + std::to_string(size);
}

struct Target {
    const Image* image = nullptr;
    std::vector<uint8_t> xbe;
    std::string host;      // SHA-1 of <exe>_host.cpp, empty when the compiler folder is deleted
    std::string xbe_sha1;
    std::string recompiler;
};

// build.sh's library has no stamp: it is current when newer than the executable it was built with and the game is the
// release it was built from. A stamped library is also out of date when the compiler changed since, so its objects
// would not come from one compiler. A machine that cannot build keeps the library it has for this xbe.
bool Current(const Target& target) {
    std::error_code ec;
    fs::file_time_type built = fs::last_write_time(CodeLibrary(*target.image), ec);
    if (ec) return false;
    std::ifstream f(StampFile(*target.image));
    bool built_release = target.image->xbe != IMAGE_XBE || target.xbe_sha1 == kImageSha1;
    // only build.sh leaves a library without a stamp, and never in a data folder: there the build was cut short
    if (!f && HasDataDir()) return false;
    if (!f) return built_release && built > fs::last_write_time(ExeDir() / target.image->exe, ec);
    std::string host, xbe_sha1, compiler;
    f >> host >> xbe_sha1 >> std::ws;
    std::getline(f, compiler);
    if (xbe_sha1 != target.xbe_sha1) return false;
    std::string now = ToolchainId();
    return now.empty() || (host == target.host && compiler == now + " " + target.recompiler);
}

// an image's xbe from the game in assets: the extracted file, else the mounted disc image
bool ReadXbe(const GameFiles& game, const char* name, std::vector<uint8_t>& out) {
    if (std::string_view(name) == IMAGE_XBE) {
        out = game.xbe;
        return true;
    }
    std::ifstream f(game.dir / name, std::ios::binary);
    if (f) {
        out.assign(std::istreambuf_iterator<char>(f), {});
        return true;
    }
    const kernel::Disc* disc = kernel::MountedDisc();
    return disc && disc->Load(name, out);
}

std::vector<Target> StaleTargets(const GameFiles& game, std::vector<Image>& images) {
    std::vector<Target> stale;
    std::string recompiler = RecompilerKey(CompilerDir());
    for (Image& image : images) {
        Target target{&image};
        target.recompiler = recompiler;
        if (!ReadXbe(game, image.xbe.c_str(), target.xbe)) {
            LOGR("Game code: no %s in the game files, %s is not built", image.xbe.c_str(), image.exe.c_str());
            continue;
        }
        image.config = ConfigFor(image.xbe, target.xbe);
        std::error_code ec;
        if (!fs::exists(ExeDir() / image.exe, ec)) continue;
        if (std::vector<uint8_t> host = ReadFile(HostSource(image)); !host.empty()) target.host = Sha1(host);
        target.xbe_sha1 = Sha1(target.xbe);
        if (Current(target)) continue;
        stale.push_back(std::move(target));
    }
    return stale;
}

// a source to compile and the object it makes
struct Job {
    fs::path source;
    fs::path object;
    fs::path work;  // the image's work folder, where the generated headers are
    uint64_t bytes = 0;
};

uint32_t PartitionCount(const Image& image) {
    try {
        toml::table t = toml::parse_file(image.config.string());
        return uint32_t(t["xbe"]["partitions"].value_or(int64_t(0)));
    } catch (const toml::parse_error&) {
        return 0;
    }
}

// Names what every object is compiled from besides the files of its work folder: the flags, the headers of the
// compiler folder and the compiler. File times cannot tell whether these changed, because a release that is unpacked
// over an older one brings the times of the day it was packed, which can be before the day the objects were built.
std::string ObjectsKey() {
    std::vector<fs::path> inputs;
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(CompilerDir() / "include", ec))
        if (e.is_regular_file(ec)) inputs.push_back(e.path());
    std::sort(inputs.begin(), inputs.end());
    inputs.push_back(CompilerDir() / "clang_compile.txt");
    std::vector<uint8_t> all;
    for (const fs::path& input : inputs) {
        std::string name = input.lexically_relative(CompilerDir()).generic_string();
        std::vector<uint8_t> bytes = ReadFile(input);
        all.insert(all.end(), name.begin(), name.end());
        all.insert(all.end(), bytes.begin(), bytes.end());
    }
    return Sha1(all) + " " + ToolchainId();
}

// deletes the objects of an image that were compiled from other inputs than these
void KeepObjectsOf(const Image& image, const std::string& key) {
    fs::path file = WorkDir(image) / "objects_key.txt";
    std::string had;
    std::getline(std::ifstream(file), had);
    if (had == key) return;
    std::error_code ec;
    std::vector<fs::path> objects;
    for (auto& e : fs::directory_iterator(WorkDir(image), ec))
        if (e.path().extension() == ".o") objects.push_back(e.path());
    for (const fs::path& object : objects) fs::remove(object, ec);
    // after the objects are gone: a start that is killed between the two finds the old key and deletes again
    std::ofstream(file) << key << "\n";
}

// the objects of an image, in the order they are linked: the generated sources, then the image's <exe>_host.cpp
std::vector<Job> ImageJobs(const Image& image) {
    fs::path work = WorkDir(image);
    std::vector<Job> jobs{{work / "x86_func_mapping.cpp", work / "x86_func_mapping.o", work}};
    for (uint32_t i = 0; i < PartitionCount(image); i++) {
        std::string name = "x86_recomp." + std::to_string(i);
        jobs.push_back({work / (name + ".cpp"), work / (name + ".o"), work});
    }
    jobs.push_back({HostSource(image), work / (image.exe + "_host.o"), work});
    return jobs;
}

// The image's sources whose object is missing, empty, or older than its source or the generated header: xbe_recomp
// writes those two only when their content changes. <exe>_host.cpp comes with the release and is small, so it is
// compiled each time.
void AddJobs(const Image& image, std::vector<Job>& jobs) {
    std::error_code ec;
    fs::file_time_type shared = fs::last_write_time(WorkDir(image) / "x86_recomp_shared.h", ec);
    for (Job& job : ImageJobs(image)) {
        job.bytes = fs::file_size(job.source, ec);
        uint64_t object_bytes = fs::file_size(job.object, ec);
        bool whole = !ec && object_bytes > 0;
        fs::file_time_type built = fs::last_write_time(job.object, ec);
        bool current = whole && built > shared && built > fs::last_write_time(job.source, ec);
        if (current && job.source != HostSource(image)) continue;
        jobs.push_back(std::move(job));
    }
}

// memory that a new process can take without pushing others out
uint64_t AvailableMemory() {
#ifdef __APPLE__
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) != KERN_SUCCESS)
        return 0;
    return (uint64_t(vm.free_count) + vm.inactive_count) * uint64_t(sysconf(_SC_PAGESIZE));
#else
    std::ifstream f("/proc/meminfo");
    for (std::string key, unit; f >> key;) {
        uint64_t kilobytes = 0;
        f >> kilobytes;
        std::getline(f, unit);
        if (key == "MemAvailable:") return kilobytes << 10;
    }
    return 0;
#endif
}

// compilers that run at once: one a logical processor, as many as the free memory holds
size_t Slots() {
    size_t by_memory = size_t(AvailableMemory() / kJobMemory);
    size_t by_cpu = std::thread::hardware_concurrency();
    return std::clamp<size_t>(std::min(by_memory, by_cpu), 1, 64);
}

// Starts and waits on the build's processes. Cancel, or the end of this object, ends them all, and so does the end of
// the game itself, however it ends: the processes share a process group with a shell that waits on a pipe. Only the
// game holds the other end of the pipe, and when that end closes the shell kills its group.
class Processes {
public:
    Processes() {
        // a launcher can leave this signal ignored, and then no process could be waited on
        signal(SIGCHLD, SIG_DFL);
        log_ = open(CompileLog().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644);
        int ends[2];
        if (pipe(ends) != 0) return;
        fcntl(ends[0], F_SETFD, FD_CLOEXEC);
        fcntl(ends[1], F_SETFD, FD_CLOEXEC);
        group_ = Spawn({"/bin/sh", "-c", "read line; kill -KILL 0"}, ends[0], 0);
        close(ends[0]);
        if (group_) alive_ = ends[1];
        else close(ends[1]);
    }
    ~Processes() {
        Cancel();
        if (group_) waitpid(group_, nullptr, 0);
        if (alive_ >= 0) close(alive_);
        if (log_ >= 0) close(log_);
    }

    // NAME=value entries that the build's processes get on top of this process's environment
    void AddEnvironment(const std::vector<std::string>& entries) { env_ = entries; }

    // 0 when it did not start; its output goes to logs/compile.log
    pid_t Start(const std::vector<std::string>& args) {
        pid_t pid = Spawn(args, -1, group_);
        if (!pid) return 0;
        setpriority(PRIO_PROCESS, id_t(pid), 10);  // the build leaves the machine usable
        live_.push_back(pid);
        return pid;
    }

    // true once the process has ended, and then ok says whether it exited cleanly
    bool Ended(pid_t pid, bool& ok) {
        int status = 0;
        pid_t ended = waitpid(pid, &status, WNOHANG);
        if (ended == 0 || (ended < 0 && errno == EINTR)) return false;
        live_.erase(std::remove(live_.begin(), live_.end(), pid), live_.end());
        ok = ended == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        return true;
    }

    // waits for them all; false when cancelled, which ends every process of the build
    bool WaitAll(const std::vector<pid_t>& processes, std::vector<bool>& ok) {
        ok.assign(processes.size(), false);
        std::vector<bool> ended(processes.size(), false);
        for (size_t left = processes.size(); left;) {
            if (g_progress.cancel) return Cancel();
            for (size_t i = 0; i < processes.size(); i++) {
                bool clean = false;
                if (ended[i] || !Ended(processes[i], clean)) continue;
                ended[i] = true;
                ok[i] = clean;
                left--;
            }
            if (left) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return true;
    }

    // Kills every process of the build with what it started (clang starts the linker): the group of the shell, or
    // each process's own group when the shell did not start. No process can be started after this. False, to return.
    bool Cancel() {
        if (group_) kill(-group_, SIGKILL);
        for (pid_t pid : live_) {
            if (!group_) kill(-pid, SIGKILL);
            waitpid(pid, nullptr, 0);
        }
        live_.clear();
        return false;
    }

private:
    // Starts a process with the given standard input (-1: none) in the process group (0: one of its own). 0 when it
    // did not start.
    pid_t Spawn(const std::vector<std::string>& args, int input, pid_t group) {
        std::vector<char*> argv;
        for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        std::vector<char*> envp;
        for (char** e = environ; e && *e; e++) {
            std::string_view entry(*e);
            std::string_view name = entry.substr(0, entry.find('=') + 1);
            bool replaced = std::any_of(env_.begin(), env_.end(), [&](const std::string& s) { return s.rfind(name, 0) == 0; });
            if (!replaced) envp.push_back(*e);
        }
        for (const std::string& entry : env_) envp.push_back(const_cast<char*>(entry.c_str()));
        envp.push_back(nullptr);

        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        if (input >= 0) posix_spawn_file_actions_adddup2(&files, input, 0);
        else posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        if (log_ >= 0) {
            posix_spawn_file_actions_adddup2(&files, log_, 1);
            posix_spawn_file_actions_adddup2(&files, log_, 2);
        }
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        short flags = POSIX_SPAWN_SETPGROUP;
#ifdef __APPLE__
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;  // the game's own files stay closed in the build's processes
#endif
        posix_spawnattr_setflags(&attr, flags);
        posix_spawnattr_setpgroup(&attr, group);
        pid_t pid = 0;
        int error = posix_spawn(&pid, argv[0], &files, &attr, argv.data(), envp.data());
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&files);
        if (error) {
            LOGE("game code: could not start %s (%s)", argv[0], std::strerror(error));
            return 0;
        }
        return pid;
    }

    int log_ = -1;
    int alive_ = -1;   // the game's end of the shell's pipe
    pid_t group_ = 0;  // the shell, and the process group it leads; 0 when it did not start
    std::vector<pid_t> live_;
    std::vector<std::string> env_;
};

// macOS: asks for Apple's Command Line Tools when the Mac has no compiler, and waits for the install to finish
bool WaitForToolchain(Toolchain& tools, Processes& run) {
    tools = FindToolchain();
    if (!tools.clang.empty()) return true;
#ifdef __APPLE__
    auto give_up = [] {
        return RecordFailure("Apple's Command Line Tools are not installed. Run xcode-select --install in Terminal, wait for "
                             "the install to finish, " + ThenAgain() + ".", CodeFailure::NoCompiler);
    };
    if (Preparing()) return give_up();
    g_progress.stage = Stage::Tools;
    LOGR("Game code: no Command Line Tools on this Mac, asking macOS to install them");
    // macOS shows its own install window; the command itself returns at once
    std::vector<bool> ok;
    if (pid_t asked = run.Start({"/usr/bin/xcode-select", "--install"}); asked && !run.WaitAll({asked}, ok)) return false;
    for (int64_t deadline = NowMs() + 3600 * 1000, next = 0; NowMs() < deadline;) {
        if (g_progress.cancel) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (NowMs() < next) continue;
        next = NowMs() + 5000;
        tools = FindToolchain();
        if (tools.clang.empty()) continue;
        LOGR("Game code: Command Line Tools found, %s", tools.clang.string().c_str());
        return true;
    }
    return give_up();
#else
    (void)run;
    return RecordFailure("The compiler folder is missing files. Extract the whole release again, " + ThenAgain() + ".",
                         CodeFailure::Release);
#endif
}

// xbe_recomp writes each image's C++ into its work folder, the images side by side
bool Translate(std::vector<Target>& targets, Processes& run) {
    std::vector<pid_t> processes;
    for (Target& target : targets) {
        fs::path work = WorkDir(*target.image);
        fs::path xbe = work / target.image->xbe;
        std::ofstream(xbe, std::ios::binary).write(reinterpret_cast<const char*>(target.xbe.data()), std::streamsize(target.xbe.size()));
        pid_t process = run.Start({(CompilerDir() / "xbe_recomp").string(), target.image->config.string(), xbe.string(),
                                   work.string(), "--xdk", (CompilerDir() / "xdk").string()});
        if (!process) return RecordFailure("xbe_recomp could not be started.");
        processes.push_back(process);
    }
    std::vector<bool> ok;
    if (!run.WaitAll(processes, ok)) return false;
    bool all = true;
    for (size_t i = 0; i < processes.size(); i++)
        if (!ok[i]) all = RecordFailure("Translating " + targets[i].image->xbe + " failed.");
    return all;
}

// an object is written beside its final name and moved there once whole. The name holds this process's number, so a
// compiler that outlived an earlier, killed start of the game cannot write into the same file.
fs::path TempObject(const Job& job) {
    fs::path temp = job.object;
    temp += "." + std::to_string(getpid()) + ".tmp";
    return temp;
}

std::vector<std::string> CompileCommand(const Job& job, const Toolchain& tools) {
    fs::path include = CompilerDir() / "include";
    return {tools.clang.string(), "@" + (CompilerDir() / "clang_compile.txt").string(), "-isystem",
            (include / "freestanding").string(), "-I", include.string(), "-I", job.work.string(), "-c",
            job.source.string(), "-o", TempObject(job).string()};
}

bool FinishJob(const Job& job, bool ok) {
    std::string name = job.work.filename().string() + "/" + job.source.filename().string();
    if (!ok) return RecordFailure("Compiling " + name + " failed.");
    std::error_code ec;
    fs::rename(TempObject(job), job.object, ec);
    if (ec) return RecordFailure("Saving the compiled " + name + " failed.");
    g_progress.bytes_done += job.bytes;
    uint32_t done = ++g_progress.files_done, total = g_progress.files_total;
    // a line each tenth of the files, for a start that nobody watches
    if (total && done * 10 / total != (done - 1) * 10 / total) LOGR("Game code: compiled %u of %u files", done, total);
    return true;
}

// what an earlier start left in writing when it was killed
void RemoveTempFiles(const Image& image) {
    std::error_code ec;
    std::vector<fs::path> stale;
    for (auto& e : fs::directory_iterator(WorkDir(image), ec))
        if (e.path().extension() == ".tmp") stale.push_back(e.path());
    for (const fs::path& path : stale) fs::remove(path, ec);
}

// the biggest files first, as many at once as Slots allows
bool Compile(std::vector<Job>& jobs, const Toolchain& tools, Processes& run) {
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.bytes > b.bytes; });
    size_t slots = Slots();
    LOGR("Game code: compiling %zu files, %zu at a time", jobs.size(), slots);
    for (const Job& job : jobs) g_progress.bytes_total += job.bytes;
    g_progress.files_total = uint32_t(jobs.size());
    g_progress.first_wave = uint32_t(std::min(slots, jobs.size()));
    g_progress.compile_start = NowMs();
    g_progress.stage = Stage::Compiling;

    std::vector<pid_t> running;
    std::vector<const Job*> running_jobs;
    size_t next = 0;
    while (next < jobs.size() || !running.empty()) {
        for (; running.size() < slots && next < jobs.size(); next++) {
            pid_t process = run.Start(CompileCommand(jobs[next], tools));
            if (!process) {
                RecordFailure("The compiler could not be started.");
                return run.Cancel();
            }
            running.push_back(process);
            running_jobs.push_back(&jobs[next]);
        }
        if (g_progress.cancel) return run.Cancel();
        bool any = false;
        for (size_t i = 0; i < running.size();) {
            bool ok = false;
            if (!run.Ended(running[i], ok)) {
                i++;
                continue;
            }
            any = true;
            if (!FinishJob(*running_jobs[i], ok)) return run.Cancel();
            running.erase(running.begin() + ptrdiff_t(i));
            running_jobs.erase(running_jobs.begin() + ptrdiff_t(i));
        }
        if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

// clang links the objects into the library, then the stamp says what it was built from and with
bool Link(const Target& target, const Toolchain& tools, Processes& run) {
    const Image& image = *target.image;
    fs::path library = CodeLibrary(image);
    fs::path temp = library;
    temp += ".tmp";
    std::vector<std::string> command{tools.clang.string(), "@" + (CompilerDir() / "clang_link.txt").string()};
    command.insert(command.end(), tools.link.begin(), tools.link.end());
    command.insert(command.end(), {"-o", temp.string()});
    for (const Job& job : ImageJobs(image)) command.push_back(job.object.string());
    fs::path stamp = StampFile(image);
    std::error_code ec;
    fs::remove(library, ec);
    if (ec) return RecordFailure("Removing " + library.filename().string() + " failed.");
    fs::remove(stamp, ec);
    if (ec) return RecordFailure("Removing " + stamp.filename().string() + " failed.");
    pid_t process = run.Start(command);
    std::string name = library.filename().string();
    if (!process) return RecordFailure("The linker could not be started.");
    g_progress.stage = Stage::Linking;
    std::vector<bool> ok;
    if (!run.WaitAll({process}, ok)) return false;
    if (ok[0]) fs::rename(temp, library, ec);
    if (!ok[0] || ec) return RecordFailure("Linking " + name + " failed.");
    std::string text = target.host + " " + target.xbe_sha1 + "\n" + ToolchainId() + " " + target.recompiler;
    if (!WriteStamp(stamp, text)) return RecordFailure("Saving " + stamp.filename().string() + " failed.");
    return true;
}

bool Build(std::vector<Target>& targets) {
    Processes run;
    Toolchain tools;
    if (!WaitForToolchain(tools, run)) return false;
    run.AddEnvironment(tools.env);
    g_progress.stage = Stage::Translating;
    LOGR("Game code: translating with %s", tools.clang.string().c_str());
    if (!Translate(targets, run)) return false;
    std::vector<Job> jobs;
    std::string key = ObjectsKey();
    for (const Target& target : targets) {
        RemoveTempFiles(*target.image);
        KeepObjectsOf(*target.image, key);
        AddJobs(*target.image, jobs);
    }
    if (!Compile(jobs, tools, run)) return false;
    LOGR("Game code: linking");
    for (const Target& target : targets)
        if (!Link(target, tools, run)) return false;
    return true;
}

// what stops a build before it starts, for the player to fix
std::optional<Failure> Blocker(const std::vector<Target>& targets) {
    const Failure missing{"The compiler folder is missing files. Extract the whole release again, " + ThenAgain() + ".",
                          CodeFailure::Release};
    std::error_code ec;
    for (const char* file : {"xbe_recomp", "clang_compile.txt", "clang_link.txt"})
        if (!fs::exists(CompilerDir() / file, ec)) return missing;
#ifdef __APPLE__
    if (!AppContents().empty() && FindToolchain().clang.empty()) return missing;
    // macOS does not start a downloaded program that still has this flag, unless the player has allowed its app
    std::string recomp = (CompilerDir() / "xbe_recomp").string();
    if (AppContents().empty() && getxattr(recomp.c_str(), "com.apple.quarantine", nullptr, 0, 0, 0) >= 0)
        return Failure{"macOS still marks the game's files as downloaded. Run this in Terminal, " + ThenAgain() +
                           ":\n\nxattr -dr com.apple.quarantine \"" + ExeDir().string() + "\"",
                       CodeFailure::Release};
#else
    if (FindToolchain().clang.empty()) return missing;
#endif
    for (const Target& target : targets) {
        if (target.recompiler.empty() || target.image->config.empty() || !fs::exists(HostSource(*target.image), ec))
            return missing;
        fs::create_directories(WorkDir(*target.image), ec);
        if (ec)
            return Failure{"The game's folder cannot be written to. Move it somewhere you can write to, such as Documents.",
                           CodeFailure::Folder};
    }
    fs::create_directories(CodeDir(), ec);
    fs::space_info space = fs::space(WorkRoot(), ec);
    if (!ec && space.available < kDiskNeeded)
        return Failure{"Preparing the game needs 1 GB of free space on the drive it is on.", CodeFailure::NoSpace};
    return std::nullopt;
}

std::string StageText() {
    switch (g_progress.stage.load()) {
        case Stage::Tools:
            return "Waiting for Apple's Command Line Tools. Choose Install in the window macOS opened.";
        case Stage::Translating:
            return "Translating the game's code";
        case Stage::Compiling:
            return "Compiling the game's code, file " +
                   std::to_string(std::min(g_progress.files_done + 1, g_progress.files_total.load())) + " of " +
                   std::to_string(g_progress.files_total);
        case Stage::Linking:
            return "Linking the game's code";
        default:
            return "Start the game now?";
    }
}

// from the rate the files compiled so far went at, once every compiler has finished one
std::string TimeLeftText() {
    if (g_progress.stage != Stage::Compiling) return {};
    uint64_t done = g_progress.bytes_done;
    if (g_progress.files_done < g_progress.first_wave || !done) return "Working out the time left";
    double elapsed = double(NowMs() - g_progress.compile_start);
    double left = elapsed * double(g_progress.bytes_total - done) / double(done);
    int minutes = int(left / 60000.0 + 0.5);
    if (minutes < 1) return "Less than a minute left";
    return "About " + std::to_string(minutes) + (minutes == 1 ? " minute left" : " minutes left");
}

float Fraction() {
    switch (g_progress.stage.load()) {
        case Stage::Tools:
        case Stage::Translating:
            return 0.0f;
        case Stage::Compiling:
            return g_progress.bytes_total ? float(g_progress.bytes_done) / float(g_progress.bytes_total) : 0.0f;
        default:
            return 1.0f;
    }
}

struct Box {
    float left, top, right, bottom;
    bool Holds(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
};

// top to bottom: a heading, the stage, the bar, then the percentage and time left, or the buttons once ready
struct Layout {
    Box heading;
    Box stage;
    Box bar;
    Box bottom;
    Box start;
    Box exit;
    Box delete_toggle;
};

Layout Arrange(float width, float unit) {
    Layout l;
    l.heading = {unit, unit, width - unit, unit * 3};
    l.stage = {unit, unit * 3, width - unit, unit * 5};
    l.bar = {unit, l.stage.bottom + unit / 2, width - unit, l.stage.bottom + unit / 2 + unit};
    l.bottom = {unit, l.bar.bottom + unit / 2, width - unit, l.bar.bottom + unit / 2 + unit * 2};
    l.exit = {l.bottom.right - unit * 8, l.bottom.top, l.bottom.right, l.bottom.bottom};
    l.start = {l.exit.left - unit * 9, l.bottom.top, l.exit.left - unit, l.bottom.bottom};
    l.delete_toggle = {l.bottom.left, l.bottom.top, l.start.left - unit, l.bottom.bottom};
    return l;
}

// the window, with what draws into it; sizes are in pixels, which a high-density display has more of than points
struct Window {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    ImFont* font = nullptr;
    float unit = 10.0f;
    float width = 520.0f, height = 130.0f;
    float pixels_per_point = 1.0f;  // mouse positions arrive in points
    int captured = -1;
#ifdef __APPLE__
    bool below_install_dialog = false;
#endif
};

enum class Align { Left, Centre, Right };

void DrawLine(const Window& w, const Box& row, const std::string& text, ImU32 color, Align align) {
    ImVec2 size = w.font->CalcTextSizeA(w.font->FontSize, 10000.0f, 0.0f, text.c_str());
    float x = row.left;
    if (align == Align::Centre) x = (row.left + row.right - size.x) / 2;
    if (align == Align::Right) x = row.right - size.x;
    float y = (row.top + row.bottom - size.y) / 2;
    ImGui::GetBackgroundDrawList()->AddText(w.font, w.font->FontSize, {float(int(x)), float(int(y))}, color, text.c_str());
}

void FillBox(const Box& box, ImU32 color) {
    ImGui::GetBackgroundDrawList()->AddRectFilled({box.left, box.top}, {box.right, box.bottom}, color);
}

// the ready page's buttons, with the controller button that presses each
void PaintChoices(const Window& w, const Layout& l) {
    FillBox(l.start, kBarFull);
    DrawLine(w, l.start, "Start (A)", kBackground, Align::Centre);
    FillBox(l.exit, kBarEmpty);
    DrawLine(w, l.exit, "Exit (B)", kText, Align::Centre);
    if (!AppContents().empty()) return;
    float middle = (l.delete_toggle.top + l.delete_toggle.bottom) / 2;
    Box box{l.delete_toggle.left, middle - w.unit / 2, l.delete_toggle.left + w.unit, middle + w.unit / 2};
    FillBox(box, kBarEmpty);
    float inset = w.unit / 4;
    if (g_delete_compiler) FillBox({box.left + inset, box.top + inset, box.right - inset, box.bottom - inset}, kBarFull);
    Box label = l.delete_toggle;
    label.left += w.unit * 3 / 2;
    DrawLine(w, label, "Delete the compiler files, " + std::to_string(g_compiler_bytes >> 20) + " MB (X)", kText, Align::Left);
}

void Paint(const Window& w) {
    Layout l = Arrange(w.width, w.unit);
    bool ready = g_progress.stage == Stage::Ready;
#ifdef __APPLE__
    const char* preparing = "Preparing the game for this Mac. This only happens once.";
#else
    const char* preparing = "Preparing the game for this computer. This only happens once.";
#endif
    FillBox({0, 0, w.width, w.height}, kBackground);
    DrawLine(w, l.heading, ready ? "The game is ready." : preparing, kText, Align::Left);
    DrawLine(w, l.stage, StageText(), kDim, Align::Left);
    FillBox(l.bar, kBarEmpty);
    FillBox({l.bar.left, l.bar.top, l.bar.left + float(int((l.bar.right - l.bar.left) * Fraction())), l.bar.bottom}, kBarFull);
    if (ready) {
        PaintChoices(w, l);
        return;
    }
    DrawLine(w, l.bottom, std::to_string(int(Fraction() * 100.0f)) + "%", kDim, Align::Left);
    DrawLine(w, l.bottom, TimeLeftText(), kDim, Align::Right);
}

// XBE_CAPTURE_DIR set: the window saves a picture of itself at each stage and halfway through the compile, so a test
// that nobody watches can show what the player saw
void Capture(Window& w) {
    if (diag::CaptureDir().empty()) return;
    constexpr const char* kNames[] = {"tools", "translating", "compiling", "linking", "ready", "compiling_half"};
    int stage = int(g_progress.stage.load());
    if (g_progress.stage == Stage::Compiling && Fraction() >= 0.5f) stage = 5;
    if (stage == w.captured) return;
    w.captured = stage;
    SDL_Surface* frame = SDL_RenderReadPixels(w.renderer, nullptr);
    if (!frame) return;
    std::error_code ec;
    fs::create_directories(diag::CaptureDir(), ec);
    SDL_SaveBMP(frame, (diag::CaptureDir() / (std::string("game_code_") + kNames[stage] + ".bmp")).string().c_str());
    SDL_DestroySurface(frame);
}

void Draw(Window& w) {
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {w.width, w.height};
    io.DeltaTime = 1.0f / 20.0f;
    ImGui::NewFrame();
    Paint(w);
    ImGui::Render();
    SDL_RenderClear(w.renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), w.renderer);
    Capture(w);
    SDL_RenderPresent(w.renderer);
}

// The window's text is in a font of the system. ImGui's built-in font, which is drawn for one small size, stands in
// on a system that has none of these.
ImFont* LoadFont(float pixels) {
    constexpr const char* kFonts[] = {
#ifdef __APPLE__
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
#endif
    };
    ImGuiIO& io = ImGui::GetIO();
    std::error_code ec;
    for (const char* path : kFonts)
        if (fs::exists(path, ec))
            if (ImFont* font = io.Fonts->AddFontFromFileTTF(path, pixels)) return font;
    ImFontConfig config;
    config.SizePixels = std::max(13.0f, float(int(pixels / 13.0f)) * 13.0f);
    return io.Fonts->AddFontDefault(&config);
}

// centred on the primary display and sized for its scale
bool OpenWindow(Window& w) {
    // the close button asks first, and the last window's close must not also arrive as the quit that asks nothing
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
#ifdef __APPLE__
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#endif
    float content = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (content <= 0.0f) content = 1.0f;
    std::string title = host::Utf8(kGame.title);
    w.window = SDL_CreateWindow(title.c_str(), int(520 * content), int(130 * content), SDL_WINDOW_HIGH_PIXEL_DENSITY);
    w.renderer = w.window ? SDL_CreateRenderer(w.window, nullptr) : nullptr;
    if (!w.renderer) {
        LOGE("Game code: no progress window: %s", SDL_GetError());
        if (w.window) SDL_DestroyWindow(w.window);
        w.window = nullptr;
        return false;
    }
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(w.window, &width, &height);
    w.width = float(width);
    w.height = float(height);
    w.pixels_per_point = SDL_GetWindowPixelDensity(w.window);
    w.unit = w.width / 52.0f;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    w.font = LoadFont(float(int(w.unit * 1.3f)));
    ImGui_ImplSDLRenderer3_Init(w.renderer);
    SDL_RaiseWindow(w.window);
    return true;
}

#ifdef __APPLE__
void KeepClearOfInstallDialog(Window& w) {
    bool waiting = g_progress.stage == Stage::Tools;
    if (waiting == w.below_install_dialog) return;
    w.below_install_dialog = waiting;
    SDL_Rect usable{};
    int height = 0;
    bool measured = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) &&
                    SDL_GetWindowSize(w.window, nullptr, &height);
    int top = waiting && measured ? usable.y + usable.h - height : SDL_WINDOWPOS_CENTERED;
    SDL_SetWindowPosition(w.window, SDL_WINDOWPOS_CENTERED, top);
}
#endif

void CloseWindow(Window& w) {
    if (w.renderer) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui::DestroyContext();
        SDL_DestroyRenderer(w.renderer);
    }
    if (w.window) SDL_DestroyWindow(w.window);
    SDL_ResetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE);
#ifdef __APPLE__
    SDL_ResetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH);
#endif
    w = {};
}

// what the compiler folder holds, shown beside the delete box
uint64_t CompilerBytes() {
    uint64_t bytes = 0;
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(CompilerDir(), ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    return bytes;
}

// the game runs from the libraries alone; a later release brings the compiler folder again
void DeleteCompiler() {
    std::error_code ec;
    fs::remove_all(CompilerDir(), ec);
    if (ec) LOGE("Game code: deleting the compiler folder failed: %s", ec.message().c_str());
    else LOGR("Game code: compiler folder deleted");
}

// not in an app, which keeps its compiler
void ToggleDelete() { g_delete_compiler = AppContents().empty() && !g_delete_compiler; }

bool AskToStop(const Window& w) {
    return Ask("Stop preparing the game? What is done so far is kept, and the next start carries on.", Unattended::AnswersYes, w.window);
}

// One event of the window. Once ready: Start, Enter or a controller's A starts the game, Exit, Escape, B or the close
// button leaves, and Space or X ticks the delete box. Before that the close button asks whether to stop. A quit from
// the system (Cmd+Q, a signal) stops the build without a question. True when the window is to close.
bool OnWindowEvent(const Window& w, const SDL_Event& e) {
    bool ready = g_progress.stage == Stage::Ready;
    switch (e.type) {
        case SDL_EVENT_QUIT:
            if (!ready) g_progress.cancel = true;
            return ready;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (!ready && AskToStop(w)) g_progress.cancel = true;
            return ready;
        case SDL_EVENT_KEY_DOWN:
            if (!ready) return false;
            if (e.key.key == SDLK_SPACE) ToggleDelete();
            if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) g_start = true;
            return g_start || e.key.key == SDLK_ESCAPE;
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (!ready || e.button.button != SDL_BUTTON_LEFT) return false;
            Layout l = Arrange(w.width, w.unit);
            float x = e.button.x * w.pixels_per_point, y = e.button.y * w.pixels_per_point;
            if (l.delete_toggle.Holds(x, y)) ToggleDelete();
            if (l.start.Holds(x, y)) g_start = true;
            return g_start || l.exit.Holds(x, y);
        }
        default:
            return false;
    }
}

// a controller's A starts, B leaves and X ticks the delete box, once ready; on the press, not the hold
bool PollController() {
    constexpr uint16_t kA = 0x1000, kB = 0x2000, kX = 0x4000;  // input::HeldOnAnyController
    static uint16_t held = 0;
    uint16_t now = input::HeldOnAnyController();
    uint16_t pressed = now & ~held;
    held = now;
    if (g_progress.stage != Stage::Ready) return false;
    if (pressed & kX) ToggleDelete();
    if (pressed & kA) g_start = true;
    return (pressed & (kA | kB)) != 0;
}

// the last lines of logs/compile.log, where a compiler's error is
std::string CompileLogTail() {
    constexpr size_t kTailBytes = 1500;
    std::ifstream f(CompileLog(), std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamoff size = f.tellg();
    std::streamoff start = size > std::streamoff(kTailBytes) ? size - std::streamoff(kTailBytes) : 0;
    std::string tail(size_t(size - start), '\0');
    f.seekg(start);
    f.read(tail.data(), std::streamsize(tail.size()));
    if (start) tail.erase(0, tail.find('\n') + 1);  // from a whole line
    return tail;
}

void ShowFailure() {
    std::string text = "Preparing the game failed. " + g_failure.text;
    if (std::string tail = CompileLogTail(); !tail.empty()) text += "\n\nThe last lines of the log:\n\n" + tail;
    text += "\n\nThe full details are in logs/compile.log.";
    ShowError("Game code", text);
}

// the build on its own thread, the window on this one; false when it failed, the player stopped it, or chose Exit
bool BuildWithWindow(std::vector<Target>& targets, const std::vector<uint8_t>& xbe) {
    if (std::optional<Failure> blocker = Blocker(targets)) {
        ShowError("Game code", blocker->text);
        return false;
    }
    SDL_DisableScreenSaver();  // no sleep while it works
    input::Init();
    Window w;
    bool window = OpenWindow(w);
    if (window) SetWindowIcon(w.window, xbe);
    bool unattended = diag::UnattendedStart() || GivenDisc();
    std::atomic<int> done{0};  // 1 built, 2 failed or stopped
    std::thread worker([&] {
        host::NameThread("game code");
        bool ok = Build(targets);
        if (ok && !unattended) g_progress.stage = Stage::Ready;
        done = ok ? 1 : 2;
    });
    bool announced = false;
    for (bool leave = false; !leave && done != 2;) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 50)) {
            do {
                input::OnEvent(e);
                leave = OnWindowEvent(w, e) || leave;
            } while (SDL_PollEvent(&e));
        }
        input::Tick();
        leave = PollController() || leave;
        if (done == 1 && !announced) {
            announced = true;
            if (window && !unattended) {
                g_compiler_bytes = CompilerBytes();
                LOGR("Game code: ready, the window asks whether to start the game");
                SDL_FlashWindow(w.window, SDL_FLASH_UNTIL_FOCUSED);
            } else {
                LOGR("Game code: ready, starting the game");
                g_start = leave = true;
            }
        }
        if (window) {
#ifdef __APPLE__
            KeepClearOfInstallDialog(w);
#endif
            Draw(w);
        }
    }
    worker.join();
    bool ok = done == 1;
    if (ok && g_delete_compiler) DeleteCompiler();
    CloseWindow(w);
    SDL_EnableScreenSaver();
    if (!ok && !g_progress.cancel) ShowFailure();
    if (!ok && g_progress.cancel) LOGR("Game code: stopped before it was done, the next start carries on");
    return ok && g_start;
}

}  // namespace

std::vector<fs::path> GameCodeFolders() {
    std::vector<fs::path> folders{CodeDir(), WorkRoot(), CompileLog().parent_path()};
    for (const Image& image : Images()) folders.push_back(WorkDir(image));
    return folders;
}

bool LoadGameCode() {
    for (const Image& image : Images())
        if (image.xbe == IMAGE_XBE && dispatch::Load(CodeLibrary(image))) return true;
    return false;
}

void DropGameCode() {
    std::error_code ec;
    for (const Image& image : Images()) {
        fs::remove(StampFile(image), ec);
        fs::remove(CodeLibrary(image), ec);
    }
}

bool PrepareGameCode(const GameFiles& game) {
    // one build at a time: a second copy of the game started meanwhile waits for it, then finds the library current
    std::error_code ec;
    fs::create_directories(DataDir() / "logs", ec);
    int lock = open((DataDir() / "logs" / "game_code.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock >= 0) flock(lock, LOCK_EX);
    std::vector<Image> images = Images();
    std::vector<Target> stale = StaleTargets(game, images);
    for (const Target& target : stale) LOGR("Game code: building %s%s", target.image->exe.c_str(), kLibrarySuffix);
    bool built = stale.empty() || BuildWithWindow(stale, game.xbe);
    if (lock >= 0) close(lock);
    if (!built) return false;
    if (LoadGameCode()) return true;
    ShowError("Game code", "The game's code could not be loaded, see the log in the logs folder.");
    return false;
}

namespace {

struct LauncherBuild {
    std::thread worker;
    std::atomic<CodeState> state{CodeState::Idle};
    std::vector<Image> images;
    std::vector<Target> stale;
} g_launcher_build;

}  // namespace

bool GameCodeStale(const GameFiles& game) {
    std::vector<Image> images = Images();
    return !StaleTargets(game, images).empty();
}

void StartGameCode(const GameFiles& game) {
    LauncherBuild& b = g_launcher_build;
    if (b.worker.joinable()) b.worker.join();
    g_progress.stage = Stage::Translating;
    g_progress.bytes_done = g_progress.bytes_total = 0;
    g_progress.files_done = g_progress.files_total = 0;
    g_progress.cancel = false;
    g_failure = {};
    b.state = CodeState::Running;
    b.worker = std::thread([&b, &game] {
        host::NameThread("game code");
        std::error_code ec;
        fs::create_directories(DataDir() / "logs", ec);
        int lock = open((DataDir() / "logs" / "game_code.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lock >= 0)
            while (flock(lock, LOCK_EX | LOCK_NB) != 0 && (errno == EWOULDBLOCK || errno == EINTR)) {
                if (g_progress.cancel) {
                    close(lock);
                    b.state = CodeState::Stopped;
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        b.images = Images();
        b.stale = StaleTargets(game, b.images);
        for (const Target& target : b.stale)
            LOGR("Game code: building %s%s behind the launcher", target.image->exe.c_str(), kLibrarySuffix);
        bool ok = true;
        if (!b.stale.empty()) {
            if (std::optional<Failure> blocker = Blocker(b.stale)) ok = RecordFailure(blocker->text, blocker->cause);
            else ok = Build(b.stale);
        }
        if (ok) {
            g_progress.stage = Stage::Ready;
            g_compiler_bytes = CompilerBytes();
        }
        if (lock >= 0) close(lock);
        b.state = ok ? CodeState::Ready : g_progress.cancel ? CodeState::Stopped : CodeState::Failed;
    });
}

CodeProgress GameCodeProgress() {
    CodeProgress p;
    p.state = g_launcher_build.state;
    p.fraction = Fraction();
    p.stage = p.state == CodeState::Ready ? "The game is ready." : StageText();
    p.time_left = TimeLeftText();
    if (p.state == CodeState::Failed) {
        p.failure = g_failure.text;
        p.cause = g_failure.cause;
        p.log_tail = CompileLogTail();
    }
    if (p.state == CodeState::Ready) p.compiler_bytes = g_compiler_bytes;
    return p;
}

void StopGameCode() { g_progress.cancel = true; }

void EndGameCode(bool delete_compiler) {
    LauncherBuild& b = g_launcher_build;
    if (b.worker.joinable()) b.worker.join();
    if (delete_compiler && b.state == CodeState::Ready) DeleteCompiler();
    b.state = CodeState::Idle;
}

}  // namespace app
