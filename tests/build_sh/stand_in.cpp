#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr char kListSeparator = ';';
const std::string kProgramSuffix = ".exe";
#else
constexpr char kListSeparator = ':';
const std::string kProgramSuffix;
#endif

constexpr int kNoStandInForThis = 99;
constexpr int kFailsAsAsked = 7;

std::string Var(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// CMake starts a compiler in a folder with a space by its 8.3 name, such as CLANG_~1.EXE, on a disk that has them.
fs::path WithLongName(const fs::path& program) {
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    const DWORD length = GetLongPathNameW(program.c_str(), name.data(), static_cast<DWORD>(name.size()));
    if (length > 0 && length < name.size()) return name.substr(0, length);
#endif
    return program;
}

fs::path FirstFolderOnPathWithClang() {
    const std::string path = Var("PATH");
    for (size_t at = 0; at <= path.size();) {
        const size_t end = std::min(path.find(kListSeparator, at), path.size());
        const fs::path folder = path.substr(at, end - at);
        if (fs::is_regular_file(folder / ("clang++" + kProgramSuffix))) return folder;
        at = end + 1;
    }
    return {};
}

std::string After(const std::vector<std::string>& args, const std::string& option) {
    const auto it = std::find(args.begin(), args.end(), option);
    return it == args.end() || it + 1 == args.end() ? "" : *(it + 1);
}

int Print(const std::string& text) {
    std::puts(text.c_str());
    return 0;
}

int Configure(const std::string& preset) {
    const fs::path out = fs::path("out/build") / preset;
    fs::create_directories(out);
    std::ofstream(out / "sdk_dir.txt") << Var("STAND_IN_SDK") << "\n";
    return Print("-- Configuring done");
}

int Build(const std::vector<std::string>& args) {
    if (After(args, "--target") == "xbe_symbols") {
        const std::string preset = After(args, "--preset");
        const fs::path out = preset.empty() ? fs::path(After(args, "--build")) : fs::path("out/build") / preset;
        fs::copy_file(Var("STAND_IN"), out / ("xbe_symbols" + kProgramSuffix), fs::copy_options::overwrite_existing);
    }
    return Print("[1/1] Linking");
}

int WriteConfigAsXbeSymbolsDoes(const std::vector<std::string>& args) {
    if (After(args, "--library").empty()) {
        std::fputs("usage: xbe_symbols <game.xbe> <sdk>/xdk --library <exe>.dll\n", stderr);
        return 1;
    }
    std::ofstream(After(args, "--out")) << "[xbe]\nlibrary = \"" << After(args, "--library") << "\"\n[symbols]\n";
    return 0;
}

int PrintClangVersion(const fs::path& program) {
    const fs::path folder = program.has_parent_path() ? program.parent_path() : FirstFolderOnPathWithClang();
    std::string version = "1.2.3", target = "x86_64-pc-windows-msvc";
    std::ifstream(folder / "clang.txt") >> version >> target;
    return Print("clang version " + version + " (https://github.com/llvm/llvm-project 0123456789ab)\nTarget: " + target +
                 "\nThread model: posix\nInstalledDir: " + folder.string());
}

bool Compiles(const std::vector<std::string>& args, const std::string& source) {
    return !source.empty() && std::any_of(args.begin(), args.end(), [&](const std::string& arg) { return fs::path(arg).filename() == source; });
}

int StartRealCompiler(const std::string& name, char** argv) {
    const std::string program = (fs::path(Var("STAND_IN_REAL_CLANG")) / (name + kProgramSuffix)).string();
#ifdef _WIN32
    std::vector<std::string> quoted;
    for (char** arg = argv; *arg; ++arg) quoted.push_back(std::string(*arg).find(' ') == std::string::npos ? *arg : '"' + std::string(*arg) + '"');
    std::vector<const char*> words;
    for (const std::string& word : quoted) words.push_back(word.c_str());
    words.push_back(nullptr);
    return static_cast<int>(_spawnv(_P_WAIT, program.c_str(), words.data()));
#else
    execv(program.c_str(), argv);
    std::perror(program.c_str());
    return kNoStandInForThis;
#endif
}

// As choice.exe: the place of the pressed key among the keys of /c, or the code that ends it from outside.
int Choice(const std::vector<std::string>& args) {
    const std::string answer = Var("STAND_IN_CHOICE");
    const size_t place = answer.empty() ? std::string::npos : After(args, "/c").find(answer);
    return place == std::string::npos ? std::atoi(answer.c_str()) : static_cast<int>(place) + 1;
}

void LogCall(const std::string& name, const std::string& line) {
    std::ofstream log(Var("STAND_IN_LOG"), std::ios::app);
    log << line << "\n  in " << fs::current_path().string() << "\n";
    if (name == "cmake") log << "  with clang++ of " << FirstFolderOnPathWithClang().string() << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string name = WithLongName(argv[0]).filename().string();
    if (!kProgramSuffix.empty() && name.ends_with(kProgramSuffix)) name.resize(name.size() - kProgramSuffix.size());
    const std::vector<std::string> args(argv + 1, argv + argc);

    if (name == "uname") return Print(Var("STAND_IN_UNAME"));
    if (name == "brew") return Print(Var("STAND_IN_BREW"));
    if (name == "vswhere") return Var("STAND_IN_VS").empty() ? 0 : Print(Var("STAND_IN_VS"));
    if (name == "clang" || name == "clang++") {
        if (args == std::vector<std::string>{"--version"}) return PrintClangVersion(argv[0]);
        if (Compiles(args, Var("STAND_IN_CUT_AT"))) return kFailsAsAsked;
        if (const std::string file = Var("STAND_IN_CHANGES"); !file.empty()) std::ofstream(file) << "changed while the build runs\n";
        return StartRealCompiler(name, argv);
    }
    if (name == "choice") return Choice(args);
    if (name == Var("STAND_IN_GAME")) {
        LogCall(name, name);
        return 0;
    }
    if (name != "cmake" && name != "xbe_symbols") {
        std::fprintf(stderr, "no build script starts %s\n", name.c_str());
        return kNoStandInForThis;
    }

    std::string line = name;
    for (const std::string& arg : args) line += " [" + arg + "]";
    LogCall(name, line);
    const std::string failing = Var("STAND_IN_FAILS");
    if (!failing.empty() && line.starts_with(failing)) {
        std::fputs("the stand-in fails\n", stderr);
        return kFailsAsAsked;
    }
    if (name == "xbe_symbols") return WriteConfigAsXbeSymbolsDoes(args);
    return After(args, "--build").empty() ? Configure(After(args, "--preset")) : Build(args);
}
