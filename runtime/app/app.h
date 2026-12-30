#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace input {
struct Pad;
}

// the host side: window, settings
namespace app {

enum class DisplayMode : uint32_t { Fullscreen, Borderless, Windowed };
inline constexpr uint32_t kFpsCapRefresh = 1;  // fps_cap: the monitor's refresh rate

// what draws the frame
enum class Renderer : uint32_t { D3D11, D3D12, Vulkan };
inline const char* RendererName(Renderer r) {
    if (r == Renderer::D3D11) return "Direct3D 11";
    return r == Renderer::Vulkan ? "Vulkan" : "Direct3D 12";
}
Renderer DefaultRenderer();  // Vulkan on Wine and Proton, Direct3D 12 where it runs, else Direct3D 11

// the shape of the picture: Auto takes the output's own
enum class Aspect : uint32_t { Auto, A4x3, A16x9, A16x10, A21x9, A32x9 };
inline constexpr const char* kAspectNames[] = {"auto", "4:3", "16:9", "16:10", "21:9", "32:9"};  // by Aspect
// HDR output, Direct3D 12 on Windows only: Auto is on while Windows runs the window's display in HDR
enum class HdrMode : uint32_t { Off, Auto, On };
inline constexpr const char* kHdrNames[] = {"off", "auto", "on"};  // by HdrMode

struct Settings {
    DisplayMode display_mode = DisplayMode::Borderless;
    uint32_t width = 0, height = 0;  // 0 is the desktop mode
    uint32_t render_percent = 100;   // of the output height
    uint32_t fps_cap = 60;           // 0 unlimited, kFpsCapRefresh the monitor's refresh rate
    bool vsync = true;
    uint32_t aniso = 0;              // 0 as the game asks
    Renderer renderer = DefaultRenderer();  // one that fails to start, or loses the GPU, gives way to the others
    bool custom_textures = true;     // images in textures\replacement\ beside the exe replace the game's
    bool dump_textures = false;      // each texture once into textures\dumps\ beside the exe
    uint32_t texture_dump_format = 0;  // 0 PNG, 1 DDS
    uint32_t audio_output = 0;         // audio::kOutputAuto, Stereo, Surround or Mono
    std::string join_ip;                   // co-op: a host past the LAN the system link search also asks
    Aspect aspect_ratio = Aspect::Auto;
    bool ultrawide = true;           // a game that can (GameInfo::hor_plus) draws more world on a shape wider than 16:9
    HdrMode hdr = HdrMode::Off;
    uint32_t hdr_paper_white = 200;  // nits the game's white is shown at in HDR
    uint32_t hdr_peak = 0;           // nits nothing goes past in HDR, 0 the display's own maximum
    bool skip_launcher = false;
    std::string disc;
};

Settings& Get();
DisplayMode EffectiveDisplayMode();
void Load();
void Save();
bool SettingsFileExists();
void LogSettings();  // every setting, as the settings file has them
void LogSystem();    // the machine and the settings, at a run's start
void StartBridge();
void ApplyDisplay();  // any thread
// Ends the game as the close button of its window does, without a question. What the player did not save is lost. Any
// thread can call it once the window is open, and it returns before the game ends.
void CloseGame();
struct Mode {
    uint32_t width, height;
};
Mode Desktop();
Mode Output();
float RenderScale(uint32_t guest_height);
// The chosen shape (aspect_ratio, for Auto the output's) is 3:2 or wider: the console reports a widescreen TV and the
// title draws its 16:9 picture, else its 4:3 one. A title reads the flag when it starts, so a change of the setting
// moves the bars at once and the title's own picture at its next start.
bool Widescreen();
// The shape the title is asked to draw when that is wider than its own 16:9 picture, else 0. It is on only when the
// chosen shape is wider than 16:9, ultrawide is on and the game sets GameInfo::hor_plus. The frame target is then
// AspectWiden() times as wide, with the console's frame in its middle at its own scale. The game's hook fills the new
// columns: it projects at HostAspect(), and the SDK scales the viewport constant GameInfo::hor_plus_scale names.
float HostAspect();
float AspectWiden();   // HostAspect() over 16:9, from 1 to 4: 1 while HostAspect() is 0
// the shape the frame is presented at: HostAspect() when that is on, else 16:9 or 4:3 as Widescreen() says
float TargetAspect();

uint32_t PaperWhiteNits();  // hdr_paper_white inside 80 to 480 nits, the range Windows offers for SDR content in HDR
uint32_t PeakNits();        // hdr_peak inside 80 to 10000 nits, or 0 for the display's own maximum
// what the renderer made of the hdr setting, set at each swap chain and each change of the window's display
struct HdrStatus {
    bool active;                // the swap chain is HDR10
    bool display_hdr;           // Windows runs the window's display in HDR
    uint32_t display_max_nits;  // the display's peak as it reports it, 0 unknown
    const char* why;            // never null: why HDR is off, or what limits it while on; "" when there is nothing to say
};
HdrStatus Hdr();
void SetHdr(const HdrStatus& status);

std::filesystem::path ExeDir();
// the folder Contents of the macOS app that the program is in, empty outside an app. Nothing is written into it,
// because that breaks the app's signature.
std::filesystem::path AppContents();
// the command line in UTF-8, the program first (prepare.cpp)
const std::vector<std::string>& Arguments();
std::optional<std::string> ArgumentValue(const std::string& name);  // "--name value" or "--name=value"
// Where the game writes: the folder of --data, else of RECOMPLAUNCHER_DATA, else for a macOS app
// ~/Library/Application Support/<file name of the program>, else beside the executable.
std::filesystem::path DataDir();
bool HasDataDir();  // false when that is beside the executable
// what the game can make again: the folder cache of such a data folder, else beside the executable
std::filesystem::path CacheDir();
// --game: start from this disc, without the launcher and without message boxes, because a controller cannot close one
const std::optional<std::filesystem::path>& GivenDisc();
bool Preparing();  // --prepare: only set the game up, without a window
int Prepare();  // the setup step of --prepare; returns the exit code of the program
inline std::filesystem::path PathFromUtf8(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
inline std::string Utf8Path(const std::filesystem::path& path) {
    std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}
// How the program ends when the game does not start. A launcher's manifest explains each number to the player, so a
// number keeps its meaning. The setup step has other numbers (SetupExit in prepare.cpp).
enum class StartFailure { NoDisc = 20, OtherRelease = 21, NoGameCode = 22, NoGraphics = 23 };
// the game in assets (game_files.cpp): its folder and this executable's xbe, from the extracted files or a disc
// image (.iso), which it mounts as D:; a failure after telling the player what is missing
struct GameFiles {
    std::filesystem::path dir;
    std::vector<uint8_t> xbe;
};
std::optional<StartFailure> FindGame(GameFiles& game);

enum class DiscState { Ready, OtherRelease, NoXbe, NotADisc, Missing };
struct DiscCheck {
    std::filesystem::path path;
    DiscState state = DiscState::Missing;
    bool image = false;
    std::string sha1;
    std::string title;
    std::string why;
};
DiscCheck CheckDisc(const std::filesystem::path& path);
bool HasXbe(const std::filesystem::path& dir);
std::vector<DiscCheck> FindDiscs();
bool OpenGame(const std::filesystem::path& path, GameFiles& game);
// A file of a disc that is not mounted, for the launcher's pictures.
class DiscFiles {
public:
    explicit DiscFiles(const std::filesystem::path& path);
    ~DiscFiles();
    DiscFiles(const DiscFiles&) = delete;
    DiscFiles& operator=(const DiscFiles&) = delete;
    // A path inside the disc, with \ or / between folders, in any case.
    bool Read(std::string_view path, std::vector<uint8_t>& out) const;
    const std::filesystem::path& Path() const { return path_; }

private:
    std::filesystem::path path_;
    struct Image;
    Image* image_ = nullptr;
};
std::string Sha1(const std::vector<uint8_t>& data);  // lower case hex
// the recompiled code, <exe>.dll, built from the game in assets when missing or out of date (game_code.cpp) and
// loaded; false after telling the player why the game cannot start, or when they chose not to start it yet
bool PrepareGameCode(const GameFiles& game);
enum class CodeState { Idle, Running, Ready, Failed, Stopped };
enum class CodeFailure { Build, NoSpace, NoCompiler, Release, Folder };
struct CodeProgress {
    CodeState state = CodeState::Idle;
    float fraction = 0.0f;
    std::string stage;
    std::string time_left;
    std::string failure;
    CodeFailure cause = CodeFailure::Build;
    std::string log_tail;  // the last lines of logs/compile.log after a failure
    uint64_t compiler_bytes = 0;
};
std::vector<std::filesystem::path> GameCodeFolders();  // where a build writes
bool LoadGameCode();  // loads the finished library into this process
void DropGameCode();  // deletes the library and its stamp, so the next build makes them again
bool GameCodeStale(const GameFiles& game);
void StartGameCode(const GameFiles& game);
CodeProgress GameCodeProgress();
void StopGameCode();
void EndGameCode(bool delete_compiler);
enum class LaunchResult { Play, Skipped, Quit };
LaunchResult RunLauncher(GameFiles& game, bool relaunched);
int Instance();  // --instance N on the command line, 0 without: a second copy on this PC for system link tests
void* Window();  // HWND
void SetWindowIcon(void* window, const std::vector<uint8_t>& xbe);
// boot splash: GameInfo::splash .bmp or .png beside the exe, up before the game window
bool OpenSplash();        // window thread, at launch; false without one, and the game window opens at once
void SplashFirstFrame();  // the game's first Swap: waits out the splash's minimum, then opens the game window
void CloseSplash();       // window thread
void OpenGameWindow(bool apply = true);  // any thread but the window thread's; returns once the window is up
// relaunched: the previous instance keeps its window up until this one has shown its first frames (handover.cpp)
bool StartHandover();   // window thread, at launch; true: the game window starts hidden
bool HandingOver();
void FinishHandover();  // any thread but the window thread's: opens the game window, lets the old instance go

// held around ImGui: the window thread's messages and the renderer's frame
std::recursive_mutex& UiLock();

class SettingList;
// RGBA, 8 bits a channel, rows top down.
struct Picture {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
};
// What a game adds to the SDK's launcher. Its look comes from the files of its launcher folder, which the build puts
// into the executable (add_xbe_image): skin.rcss after the SDK's style sheet, disc.rcss after that while a disc that
// can start is chosen, its pictures, and fonts (.ttf, .otf). A launcher folder beside the executable takes the place
// of both while a skin is made.
struct Launcher {
    // Adds the game's settings and presets, and can change or hide the SDK's.
    void (*settings)(SettingList& list) = nullptr;
    // Makes the picture a skin names "disc:<name>" from the player's disc. False when it has none of that name.
    bool (*picture)(const char* name, const DiscFiles& disc, Picture& out) = nullptr;
    // Changes the rules of disc.rcss for the chosen disc: rcss comes in as the text of that file, empty when the skin
    // has none, and goes out as the rules the launcher uses. A game puts in what it reads from the disc, such as
    // colours. False: no rules for this disc. The launcher calls it in its window thread each time a disc that can
    // start is chosen, and waits for it.
    bool (*style)(const DiscFiles& disc, std::string& rcss) = nullptr;
};

// what the game repo defines once
struct Option {  // a setting in the settings file, flag or value
    const char* key;
    bool* flag;
    uint32_t* value;
};
struct GameInfo {
    const wchar_t* title;        // window and splash
    const wchar_t* short_title;  // message boxes
    const wchar_t* name;         // window classes, crash dumps, handover event
    const char* log;             // log prefix
    const char* settings;        // settings file beside the exe
    const wchar_t* splash;       // .bmp or .png beside the exe
    const wchar_t* missing;      // message when neither the game files nor a disc image are found
    std::vector<std::pair<const char*, const char*>> images;  // xbe file name, executable name
    std::vector<Option> options;
    // the settings file's toml::table, for what options cannot hold
    void (*load)(const void* table);
    void (*save)(void* table);
    void (*init)();                // after the settings load, before the window and boot
    void (*loaded)();              // image in memory, before its entry runs
    void (*window)(void* hwnd);    // the game window is up, before boot
    // window thread, each message after ImGui's; true returns result instead of the host's handling
    bool (*message)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
    void (*ui)(double fps);        // each frame inside the ImGui frame, UiLock held
    void (*pad)(int port, input::Pad& pad);  // a polled pad before the game gets it
    void (*rumble)(int port, uint16_t& left, uint16_t& right);
    // The rows of the console's frame that hold picture. A TV overscanned the 480-line signal, so a
    // title could draw a shorter picture inside the frame and no console ever showed the dead rows;
    // a PC window has no overscan and shows them as black bars at the top and bottom. The host
    // presents these rows alone, scaled to the output. Height 0 presents the whole frame.
    uint32_t picture_top = 0, picture_height = 0;
    // xbe file name, SHA-1: other releases the executable runs, each from its own [xbe] named config
    std::vector<std::pair<const char*, const char*>> releases;
    // The game hooks its projection to app::HostAspect(). Without that hook a wider frame target shows nothing new at
    // the sides, so the SDK widens the frame only for a game that sets this.
    bool hor_plus = false;
    // The hardware register (the Direct3D register plus 96) of the vertex constant whose x is the viewport scale of
    // the title's 3-D programs: 58 is the library's own c-38. A projection at HostAspect() puts the wider view into the
    // same clip space, so for a draw into the widened frame the SDK multiplies this x by the frame's growth. A program
    // that does not read the register, such as the title's 2-D one, keeps its size and only moves to the middle.
    uint32_t hor_plus_scale = 58;
    // The launcher shows before each start while this is set and the player has not turned it off.
    const Launcher* launcher = nullptr;
};
extern const GameInfo kGame;

// sleeps out the rest of the frame for the fps cap
void Pace();
// the frames a second Pace keeps to, 0 for none
uint32_t FpsCap();

}  // namespace app
