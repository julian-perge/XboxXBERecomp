#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>

#include "app/app.h"
#include "app/setting_list.h"
#include "app/title_image.h"
#include "audio/audio.h"
#include "core/diag.h"
#include "core/input.h"
#include "core/log.h"
#include "image_symbols.h"
#include "launcher/launcher.h"
#include "launcher/script.h"
#ifndef _WIN32
#include "core/host.h"
#endif

namespace app {

namespace {

namespace fs = std::filesystem;

constexpr float kLayoutWidth = 1280.0f, kLayoutHeight = 720.0f;
constexpr uint64_t kRepeatDelayMs = 380, kRepeatMs = 90;

std::string Narrow(const std::wstring& wide) {
#ifdef _WIN32
    int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string text(size_t(std::max(length, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), text.data(), length, nullptr, nullptr);
    return text;
#else
    return host::Utf8(wide);
#endif
}

bool ShiftHeld() {
#ifdef _WIN32
    return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
#elif defined(__APPLE__)
    return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskShift) != 0;
#else
    void* x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!x11) return false;
    using Open = void* (*)(const char*);
    using Close = int (*)(void*);
    using Keymap = int (*)(void*, char*);
    using Code = unsigned char (*)(void*, unsigned long);
    auto open = reinterpret_cast<Open>(dlsym(x11, "XOpenDisplay"));
    auto close = reinterpret_cast<Close>(dlsym(x11, "XCloseDisplay"));
    auto keymap = reinterpret_cast<Keymap>(dlsym(x11, "XQueryKeymap"));
    auto code = reinterpret_cast<Code>(dlsym(x11, "XKeysymToKeycode"));
    bool held = false;
    if (void* display = open && close && keymap && code ? open(nullptr) : nullptr) {
        char keys[32] = {};
        keymap(display, keys);
        for (unsigned long sym : {0xFFE1ul, 0xFFE2ul}) {
            unsigned char k = code(display, sym);
            held = held || (k && (keys[k / 8] >> (k % 8) & 1));
        }
        close(display);
    }
    dlclose(x11);
    return held;
#endif
}

bool BackHeldOnController() {
    for (uint64_t until = SDL_GetTicks() + 250; SDL_GetTicks() < until;) {
#ifndef _WIN32
        input::Tick();
#endif
        SDL_UpdateGamepads();
        int count = 0;
        bool held = false;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
            for (int i = 0; i < count; i++)
                if (SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]))
                    held = held || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK);
            SDL_free(ids);
        }
        if (held || count) return held;
        SDL_Delay(25);
    }
    return false;
}

bool SteamDeck() {
    if (const char* deck = std::getenv("SteamDeck"); deck && std::string(deck) == "1") return true;
#ifdef __linux__
    auto read = [](const char* path) {
        std::string text;
        std::getline(std::ifstream(path), text);
        return text;
    };
    std::string product = read("/sys/class/dmi/id/product_name");
    return read("/sys/class/dmi/id/sys_vendor") == "Valve" && (product == "Jupiter" || product == "Galileo");
#else
    return false;
#endif
}

std::string DiscName(const DiscCheck& check) {
    if (!check.title.empty()) return check.title;
    if (check.state == DiscState::Ready) return Narrow(kGame.title);
    return Utf8Path(check.path.filename());
}

std::string Escape(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\n') out += "<br/>";
        else out += c;
    }
    return out;
}

const char* StateName(DiscState state) {
    switch (state) {
        case DiscState::Ready:
            return "ready";
        case DiscState::OtherRelease:
            return "other-release";
        case DiscState::NoXbe:
            return "no-xbe";
        case DiscState::NotADisc:
            return "not-a-disc";
        default:
            return "missing";
    }
}

const char* CodeStateName(CodeState state) {
    switch (state) {
        case CodeState::Running:
            return "running";
        case CodeState::Ready:
            return "ready";
        case CodeState::Failed:
            return "failed";
        case CodeState::Stopped:
            return "stopped";
        default:
            return "idle";
    }
}

enum class Device { Keyboard, Mouse, Pad };
enum class Command { Up, Down, Left, Right, Select, Back, PrevTab, NextTab, Play, Default };

struct DialogButton {
    std::string label;
    std::function<void()> act;
};

struct PickState {
    std::mutex lock;
    std::optional<fs::path> path;
};

class Ui : public Rml::EventListener {
public:
    Ui(GameFiles& game, SDL_Window* window, SDL_Renderer* renderer) : game_(game), window_(window), renderer_(renderer) {}

    bool Open();
    LaunchResult Run(launcher::Script* script);
    void Close();
    void ProcessEvent(Rml::Event& event) override;

private:
    std::vector<Rml::Element*> NavElements();
    Rml::Element* Find(const std::string& action);
    Rml::Element* FocusElement() { return Find(focus_); }
    void SetFocus(const std::string& action, bool scroll, bool from_mouse = false);
    void FocusPageStart();
    void Move(int dx, int dy);
    void Do(Command command);
    void Activate(const std::string& action, int dir = 1);
    void Back();
    void ShowPage(const std::string& page);
    void ShowTab(const std::string& tab);
    void StepTab(int dir);
    void BuildTabs();
    void BuildRows();
    void BuildPresets();
    void BuildDiscPage();
    void BuildBrowse();
    void Refresh();
    void UpdateHelp();
    void UpdateHints();
    void UpdateBuild();
    void ChooseDisc(const DiscCheck& check, bool by_player);
    void LoadDiscArt();
    bool DiscPicture(const std::string& name, Picture& out) const;
    bool PlayAllowed(std::string& why) const;
    void Play(bool confirmed = false);
    void OpenDialog(const std::string& title, const std::string& text, std::vector<DialogButton> buttons,
                    size_t focus = 0);
    void CloseDialog();
    void OnKey(const SDL_KeyboardEvent& key);
    void OnPadButton(const SDL_GamepadButtonEvent& button);
    void Repeat(uint64_t now);
    void Resize();
    void Render();
    std::string Query(const std::string& what);
    fs::path BrowseStart() const;
    void SystemBrowse(bool folder);
    std::string Glyph(Command command) const;

    GameFiles& game_;
    SDL_Window* window_;
    SDL_Renderer* renderer_;
    std::unique_ptr<launcher::Renderer> render_;
    std::unique_ptr<launcher::System> system_;
    launcher::Files files_;
    std::vector<std::vector<uint8_t>> fonts_;
    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* doc_ = nullptr;

    std::string page_ = "home";
    std::string tab_;
    std::string focus_;
    std::string page_focus_;
    Device device_ = Device::Keyboard;
    SDL_GamepadType pad_type_ = SDL_GAMEPAD_TYPE_STANDARD;
    std::optional<DiscCheck> disc_;
    bool disc_by_player_ = false;
    std::vector<DiscCheck> found_;
    std::vector<uint8_t> disc_xbe_;
    std::unique_ptr<DiscFiles> disc_files_;
    bool disc_art_ = false;
    bool disc_style_ = false;
    Rml::SharedPtr<Rml::StyleSheetContainer> base_sheet_;
    fs::path browse_dir_;
    std::vector<std::pair<fs::path, bool>> browse_entries_;
    bool browse_roots_ = false;
    std::vector<DialogButton> dialog_;
    std::string dialog_return_;
    bool delete_compiler_ = false;
    bool building_ = false;
    bool quit_ = false;
    bool play_ = false;
    bool quit_after_stop_ = false;
    bool stop_asked_ = false;
    std::string build_buttons_;
    std::optional<Command> held_;
    uint64_t held_next_ = 0;
    std::optional<Command> stick_;
    uint64_t stick_next_ = 0;
    std::shared_ptr<PickState> pick_ = std::make_shared<PickState>();
    fs::path shot_;
};

bool Ui::Open() {
    render_ = std::make_unique<launcher::Renderer>(renderer_);
    system_ = std::make_unique<launcher::System>(window_);
    render_->pictures = [this](const std::string& name, Picture& out) {
        bool made = DiscPicture(name, out);
        if (made) LOGR("launcher: picture disc:%s, %u by %u", name.c_str(), out.width, out.height);
        else LOGW("launcher: no picture disc:%s", name.c_str());
        return made;
    };
    Rml::SetRenderInterface(render_.get());
    Rml::SetSystemInterface(system_.get());
    Rml::SetFileInterface(&files_);
    if (!Rml::Initialise()) return false;
    for (const std::string& name : launcher::FontFiles()) {
        std::vector<uint8_t> bytes;
        if (!launcher::ReadFile(name, bytes)) continue;
        fonts_.push_back(std::move(bytes));
        const std::vector<uint8_t>& kept = fonts_.back();
        if (!Rml::LoadFontFace({reinterpret_cast<const Rml::byte*>(kept.data()), kept.size()}, "",
                               Rml::Style::FontStyle::Normal))
            LOGW("launcher: font %s did not load", name.c_str());
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    context_ = Rml::CreateContext("launcher", {w, h});
    if (!context_) return false;
    Resize();
    doc_ = context_->LoadDocument("launcher.rml");
    if (!doc_) {
        LOGE("launcher: launcher.rml did not load");
        return false;
    }
    if (const Rml::StyleSheetContainer* sheet = doc_->GetStyleSheetContainer())
        base_sheet_ = sheet->CombineStyleSheetContainer(Rml::StyleSheetContainer());
    doc_->AddEventListener(Rml::EventId::Click, this);
    doc_->AddEventListener(Rml::EventId::Mouseover, this);
    doc_->Show();

    std::string title = Narrow(kGame.title);
    doc_->GetElementById("brand-title")->SetInnerRML(Escape(title));
    doc_->GetElementById("side-foot")->SetInnerRML(Escape(std::string(IMAGE_XBE) + " recompiled"));
    if (!SettingsFileExists()) {
        const char* first = SteamDeck() ? "Steam Deck" : "Recommended";
        if (const Preset* preset = Registry().FindPreset(first)) {
            ApplyPreset(*preset);
            LOGR("launcher: first start, the %s preset is set", first);
        }
    }
    found_ = FindDiscs();
    for (const DiscCheck& check : found_) {
        LOGR("launcher: disc %s: %s", app::Utf8Path(check.path).c_str(), StateName(check.state));
        bool usable = check.state == DiscState::Ready || check.state == DiscState::OtherRelease;
        bool chosen = usable && !Get().disc.empty() && check.path == PathFromUtf8(Get().disc);
        if (chosen) ChooseDisc(check, true);
    }
    if (!disc_)
        for (const DiscCheck& check : found_)
            if (check.state == DiscState::Ready && !disc_) ChooseDisc(check, false);
    BuildTabs();
    BuildPresets();
    ShowPage("home");
    std::string why;
    SetFocus(PlayAllowed(why) ? "play" : "disc", false);
    Refresh();
    return true;
}

void Ui::Resize() {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    context_->SetDimensions({w, h});
    context_->SetDensityIndependentPixelRatio(std::min(float(w) / kLayoutWidth, float(h) / kLayoutHeight));
}

std::vector<Rml::Element*> Ui::NavElements() {
    doc_->UpdateDocument();
    Rml::ElementList all;
    doc_->QuerySelectorAll(all, ".nav");
    Rml::Element* dialog = doc_->GetElementById("dialog");
    bool modal = !dialog_.empty();
    std::vector<Rml::Element*> out;
    for (Rml::Element* e : all) {
        if (!e->IsVisible(true)) continue;
        bool in_dialog = false;
        for (Rml::Element* p = e; p; p = p->GetParentNode())
            if (p == dialog) in_dialog = true;
        if (modal != in_dialog) continue;
        if (building_ && e->IsClassSet("tab")) continue;
        out.push_back(e);
    }
    return out;
}

Rml::Element* Ui::Find(const std::string& action) {
    if (action.empty()) return nullptr;
    for (Rml::Element* e : NavElements())
        if (e->GetAttribute<Rml::String>("data-action", "") == action) return e;
    return nullptr;
}

void Ui::SetFocus(const std::string& action, bool scroll, bool from_mouse) {
    focus_ = action;
    Rml::ElementList all;
    doc_->QuerySelectorAll(all, ".nav");
    Rml::Element* focused = nullptr;
    for (Rml::Element* e : all) {
        bool on = e->GetAttribute<Rml::String>("data-action", "") == action;
        e->SetClass("focus", on);
        if (on && e->IsVisible(true)) focused = e;
    }
    if (focused && scroll)
        focused->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest));
    if (action.rfind("tab:", 0) == 0) {
        if (!from_mouse) {
            std::string tab = action.substr(4);
            if (tab == "home") ShowPage("home");
            else ShowTab(tab);
        }
    } else if (dialog_.empty()) {
        page_focus_ = action;
    }
    UpdateHelp();
    UpdateHints();
}

void Ui::FocusPageStart() {
    if (page_ == "home") {
        std::string why;
        SetFocus(PlayAllowed(why) ? "play" : "disc", true);
        return;
    }
    for (Rml::Element* e : NavElements())
        if (!e->IsClassSet("tab")) {
            SetFocus(e->GetAttribute<Rml::String>("data-action", ""), true);
            return;
        }
}

void Ui::Move(int dx, int dy) {
    Rml::Element* from = FocusElement();
    std::vector<Rml::Element*> all = NavElements();
    if (!from) {
        if (!all.empty()) SetFocus(all.front()->GetAttribute<Rml::String>("data-action", ""), true);
        return;
    }
    auto box = [](Rml::Element* e) {
        Rml::Vector2f at = e->GetAbsoluteOffset(Rml::BoxArea::Border);
        Rml::Vector2f size = e->GetBox().GetSize(Rml::BoxArea::Border);
        return std::pair{at, at + size};
    };
    auto [a0, a1] = box(from);
    Rml::Vector2f ac = (a0 + a1) * 0.5f;
    Rml::Element* best = nullptr;
    float best_score = 0;
    for (Rml::Element* e : all) {
        if (e == from) continue;
        auto [b0, b1] = box(e);
        Rml::Vector2f bc = (b0 + b1) * 0.5f;
        float primary = dx ? (bc.x - ac.x) * float(dx) : (bc.y - ac.y) * float(dy);
        if (primary <= 1.0f) continue;
        float gap = dx ? std::max({0.0f, b0.y - a1.y, a0.y - b1.y}) : std::max({0.0f, b0.x - a1.x, a0.x - b1.x});
        float score = primary + gap * 3.0f;
        if (!best || score < best_score) {
            best = e;
            best_score = score;
        }
    }
    if (best) SetFocus(best->GetAttribute<Rml::String>("data-action", ""), true);
}

void Ui::ShowPage(const std::string& page) {
    page_ = page;
    doc_->SetClass("building", building_);
    for (const char* p : {"home", "settings", "disc", "browse", "build"})
        doc_->GetElementById(std::string("page-") + p)->SetClass("shown", page == p);
    Rml::ElementList tabs;
    doc_->QuerySelectorAll(tabs, ".tab");
    for (Rml::Element* t : tabs) {
        std::string action = t->GetAttribute<Rml::String>("data-action", "");
        t->SetClass("active", page == "settings" ? action == "tab:" + tab_ : action == "tab:home" && page != "build");
    }
    UpdateHints();
}

void Ui::ShowTab(const std::string& tab) {
    tab_ = tab;
    doc_->GetElementById("settings-title")->SetInnerRML(Escape(tab));
    BuildRows();
    ShowPage("settings");
}

void Ui::StepTab(int dir) {
    if (building_ || !dialog_.empty()) return;
    std::vector<std::string> order{"home"};
    for (const std::string& t : Registry().tabs) order.push_back(t);
    std::string now = page_ == "settings" ? tab_ : "home";
    auto it = std::find(order.begin(), order.end(), now);
    size_t at = it == order.end() ? 0 : size_t(it - order.begin());
    std::string next = order[(at + order.size() + size_t(dir)) % order.size()];
    if (next == "home") ShowPage("home");
    else ShowTab(next);
    FocusPageStart();
}

void Ui::BuildTabs() {
    std::string rml = "<div class=\"tab nav\" data-action=\"tab:home\">Home</div>";
    for (const std::string& tab : Registry().tabs) {
        bool any = false;
        for (const SettingDef& def : Registry().settings) any = any || def.place.tab == tab;
        if (any) rml += "<div class=\"tab nav\" data-action=\"tab:" + Escape(tab) + "\">" + Escape(tab) + "</div>";
    }
    doc_->GetElementById("tabs")->SetInnerRML(rml);
}

void Ui::BuildRows() {
    std::vector<std::string> groups;
    for (const SettingDef& def : Registry().settings)
        if (def.place.tab == tab_ && std::find(groups.begin(), groups.end(), def.place.group) == groups.end())
            groups.push_back(def.place.group);
    std::string rml;
    bool first = true;
    for (const std::string& group : groups) {
        if (!group.empty()) {
            rml += "<div class=\"group" + std::string(first ? " first" : "") + "\">" + Escape(group) + "</div>";
            first = false;
        }
        for (const SettingDef& def : Registry().settings) {
            if (def.place.tab != tab_ || def.place.group != group) continue;
            rml += "<div class=\"row nav\" data-action=\"set:" + Escape(def.key) + "\"><div class=\"label\">" +
                   Escape(def.place.label) + "</div><div class=\"value\"><span class=\"arrow left\">&lt;</span>"
                   "<span class=\"text\"></span><span class=\"arrow right\">&gt;</span></div></div>";
        }
    }
    doc_->GetElementById("rows")->SetInnerRML(rml);
    Refresh();
}

void Ui::BuildPresets() {
    std::string rml;
    for (size_t i = 0; i < Registry().presets.size(); i++)
        rml += "<div class=\"preset nav\" data-action=\"preset:" + std::to_string(i) + "\">" +
               Escape(Registry().presets[i].name) + "</div>";
    rml += "<div class=\"preset custom\" id=\"preset-custom\">Custom</div>";
    doc_->GetElementById("presets")->SetInnerRML(rml);
}

void Ui::BuildDiscPage() {
    found_ = FindDiscs();
    std::string buttons =
        "<div class=\"button nav\" data-action=\"browse-here\">Browse here</div>"
        "<div class=\"button nav\" data-action=\"browse-file\">Disc image&#8230;</div>"
        "<div class=\"button nav\" data-action=\"browse-folder\">Folder&#8230;</div>";
    doc_->GetElementById("disc-buttons")->SetInnerRML(buttons);
    std::string rml;
    for (size_t i = 0; i < found_.size(); i++) {
        const DiscCheck& c = found_[i];
        const char* tone = c.state == DiscState::Ready ? "ready" : c.state == DiscState::OtherRelease ? "warn" : "bad";
        std::string name = DiscName(c);
        rml += "<div class=\"entry nav\" data-action=\"pick:" + std::to_string(i) + "\"><div class=\"kind\">" +
               (c.image ? "Disc image" : "Folder") + "</div><div class=\"name\">" + Escape(name) +
               "<div class=\"detail\">" + Escape(Utf8Path(c.path)) + "</div></div><div class=\"state " + tone + "\">" +
               Escape(c.state == DiscState::Ready ? "Ready" : c.why) + "</div></div>";
    }
    if (found_.empty())
        rml = std::string("<div class=\"page-text\">") +
              (AppContents().empty() ? "No disc was found beside the game. Put the disc image or the game's files in the "
                                       "assets folder, or browse for them."
                                     : "No disc was chosen. Browse for the disc image or the folder with the game's files.") +
              "</div>";
    doc_->GetElementById("disc-list")->SetInnerRML(rml);
}

void Ui::BuildBrowse() {
    browse_entries_.clear();
    std::error_code ec;
    std::string rml;
    if (browse_roots_) {
        doc_->GetElementById("browse-path")->SetInnerRML("This computer");
#ifdef _WIN32
        DWORD drives = GetLogicalDrives();
        for (int d = 0; d < 26; d++)
            if (drives & (1u << d)) browse_entries_.push_back({fs::path(std::string(1, char('A' + d)) + ":\\"), true});
#else
        browse_entries_.push_back({fs::path("/"), true});
        if (const char* home = std::getenv("HOME")) browse_entries_.push_back({fs::path(home), true});
#endif
    } else {
        doc_->GetElementById("browse-path")->SetInnerRML(Escape(Utf8Path(browse_dir_)));
        if (HasXbe(browse_dir_))
            rml += "<div class=\"entry nav\" data-action=\"browse-use\"><div class=\"kind\">Use</div><div "
                   "class=\"name\">Use this folder</div></div>";
        rml += "<div class=\"entry nav\" data-action=\"browse-up\"><div class=\"kind\">Up</div><div "
               "class=\"name\">..</div></div>";
        std::vector<std::pair<fs::path, bool>> dirs, images;
        fs::directory_iterator it(browse_dir_, fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const fs::directory_entry& e = *it;
            std::string name = Utf8Path(e.path().filename());
            if (name.empty() || name[0] == '.' || name[0] == '$') continue;
            std::error_code type_ec;
            if (e.is_directory(type_ec)) {
                dirs.push_back({e.path(), true});
            } else {
                std::string ext = Utf8Path(e.path().extension());
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                if (ext == ".iso" || ext == ".xiso") images.push_back({e.path(), false});
            }
            if (dirs.size() + images.size() > 400) break;
        }
        std::sort(dirs.begin(), dirs.end());
        std::sort(images.begin(), images.end());
        browse_entries_ = images;
        browse_entries_.insert(browse_entries_.end(), dirs.begin(), dirs.end());
    }
    for (size_t i = 0; i < browse_entries_.size(); i++) {
        auto& [path, dir] = browse_entries_[i];
        std::string name = browse_roots_ ? Utf8Path(path) : Utf8Path(path.filename());
        rml += "<div class=\"entry nav\" data-action=\"browse:" + std::to_string(i) + "\"><div class=\"kind\">" +
               (dir ? "Folder" : "Disc image") + "</div><div class=\"name\">" + Escape(name) + "</div></div>";
    }
    doc_->GetElementById("browse-list")->SetInnerRML(rml);
}

void Ui::Refresh() {
    SettingList& list = Registry();
    Rml::ElementList rows;
    doc_->QuerySelectorAll(rows, ".row");
    for (Rml::Element* row : rows) {
        std::string key = row->GetAttribute<Rml::String>("data-action", "").substr(4);
        const SettingDef* def = list.Find(key);
        if (!def) continue;
        std::string value = def->get();
        row->SetClass("locked", Locked(*def));
        row->SetClass("changed", value != def->fallback);
        Rml::ElementList text;
        row->QuerySelectorAll(text, ".text");
        if (!text.empty()) text[0]->SetInnerRML(Escape(ValueLabel(*def, value)));
    }
    const Preset* current = CurrentPreset();
    for (size_t i = 0; i < list.presets.size(); i++)
        if (Rml::Element* e = doc_->QuerySelector("[data-action=preset:" + std::to_string(i) + "]"))
            e->SetClass("current", current == &list.presets[i]);
    if (Rml::Element* custom = doc_->GetElementById("preset-custom")) custom->SetClass("current", !current);

    Rml::Element* state = doc_->GetElementById("disc-state");
    if (disc_) {
        std::string name = DiscName(*disc_);
        doc_->GetElementById("disc-title")->SetInnerRML(Escape(name));
        doc_->GetElementById("disc-path")->SetInnerRML(Escape(Utf8Path(disc_->path)));
        state->SetInnerRML(Escape(disc_->why));
        state->SetClass("ready", disc_->state == DiscState::Ready);
        state->SetClass("warn", disc_->state == DiscState::OtherRelease);
        state->SetClass("bad", disc_->state != DiscState::Ready && disc_->state != DiscState::OtherRelease);
    } else {
        doc_->GetElementById("disc-title")->SetInnerRML("No game disc");
        doc_->GetElementById("disc-path")->SetInnerRML("");
        state->SetInnerRML("Choose the disc image or the folder of the game's files.");
        state->SetClass("ready", false);
        state->SetClass("warn", false);
        state->SetClass("bad", true);
    }
    std::string why;
    bool allowed = PlayAllowed(why);
    doc_->GetElementById("play")->SetClass("off", !allowed);
    doc_->GetElementById("play-why")->SetInnerRML(Escape(why));
    UpdateHelp();
    UpdateHints();
}

void Ui::UpdateHelp() {
    std::string title, text, note;
    bool locked = false;
    if (focus_.rfind("set:", 0) == 0) {
        if (const SettingDef* def = Registry().Find(focus_.substr(4))) {
            title = def->place.label;
            text = def->place.help;
            std::string reason = def->locked ? def->locked() : std::string();
            locked = !reason.empty();
            note = locked ? reason : "Default: " + ValueLabel(*def, def->fallback);
        }
    }
    if (Rml::Element* e = doc_->GetElementById("help-title")) e->SetInnerRML(Escape(title));
    if (Rml::Element* e = doc_->GetElementById("help-text")) e->SetInnerRML(Escape(text));
    if (Rml::Element* e = doc_->GetElementById("help-note")) {
        e->SetInnerRML(Escape(note));
        e->SetClass("locked", locked);
    }
    std::string preset_help;
    if (focus_.rfind("preset:", 0) == 0) {
        size_t i = std::stoul(focus_.substr(7));
        if (i < Registry().presets.size()) preset_help = Registry().presets[i].help;
    } else if (const Preset* current = CurrentPreset()) {
        preset_help = current->name + ": " + current->help;
    } else {
        preset_help = "Custom: your own settings. A preset sets them all at once.";
    }
    if (Rml::Element* e = doc_->GetElementById("preset-help")) e->SetInnerRML(Escape(preset_help));
}

std::string Ui::Glyph(Command command) const {
    bool pad = device_ == Device::Pad;
    auto face = [&](SDL_GamepadButton button) {
        switch (SDL_GetGamepadButtonLabelForType(pad_type_, button)) {
            case SDL_GAMEPAD_BUTTON_LABEL_A:
                return std::string("A");
            case SDL_GAMEPAD_BUTTON_LABEL_B:
                return std::string("B");
            case SDL_GAMEPAD_BUTTON_LABEL_X:
                return std::string("X");
            case SDL_GAMEPAD_BUTTON_LABEL_Y:
                return std::string("Y");
            case SDL_GAMEPAD_BUTTON_LABEL_CROSS:
                return std::string("&#215;");
            case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE:
                return std::string("O");
            case SDL_GAMEPAD_BUTTON_LABEL_SQUARE:
                return std::string("[ ]");
            case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE:
                return std::string("&#916;");
            default:
                return std::string("?");
        }
    };
    bool playstation = pad_type_ == SDL_GAMEPAD_TYPE_PS3 || pad_type_ == SDL_GAMEPAD_TYPE_PS4 ||
                       pad_type_ == SDL_GAMEPAD_TYPE_PS5;
    bool nintendo = pad_type_ >= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO &&
                    pad_type_ <= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
    switch (command) {
        case Command::Select:
            return pad ? face(SDL_GAMEPAD_BUTTON_SOUTH) : "Enter";
        case Command::Back:
            return pad ? face(SDL_GAMEPAD_BUTTON_EAST) : "Esc";
        case Command::Default:
            return pad ? face(SDL_GAMEPAD_BUTTON_NORTH) : "R";
        case Command::PrevTab:
            return pad ? (playstation ? "L1" : nintendo ? "L" : "LB") : "Q";
        case Command::NextTab:
            return pad ? (playstation ? "R1" : nintendo ? "R" : "RB") : "E";
        case Command::Play:
            return pad ? (playstation ? "Options" : nintendo ? "+" : "Start") : "P";
        case Command::Left:
        case Command::Right:
            return pad ? "D-pad" : "&lt; &gt;";
        default:
            return "";
    }
}

void Ui::UpdateHints() {
    std::vector<std::pair<Command, std::string>> hints;
    if (!dialog_.empty()) {
        hints = {{Command::Select, "Choose"}, {Command::Back, "Cancel"}};
    } else if (building_) {
        hints = {{Command::Select, "Choose"}, {Command::Back, "Stop"}};
    } else {
        if (focus_.rfind("set:", 0) == 0)
            hints = {{Command::Left, "Change"}, {Command::Default, "Default"}};
        else
            hints = {{Command::Select, "Choose"}};
        if (page_ != "home" || focus_.rfind("tab:", 0) != 0) hints.push_back({Command::Back, "Back"});
        hints.push_back({Command::NextTab, "Pages"});
        std::string why;
        if (PlayAllowed(why)) hints.push_back({Command::Play, "Play"});
    }
    std::string rml;
    bool key = device_ != Device::Pad;
    std::string glyph = std::string("<span class=\"glyph") + (key ? " key" : "") + "\">";
    for (auto& [command, label] : hints) {
        rml += "<span class=\"hint\">";
        if (command == Command::NextTab) rml += glyph + Glyph(Command::PrevTab) + "</span>";
        rml += glyph + Glyph(command) + "</span>";
        rml += Escape(label) + "</span>";
    }
    if (Rml::Element* e = doc_->GetElementById("hints")) e->SetInnerRML(rml);
}

void Ui::ChooseDisc(const DiscCheck& check, bool by_player) {
    disc_ = check;
    disc_by_player_ = by_player;
    if (by_player && (check.state == DiscState::Ready || check.state == DiscState::OtherRelease))
        Get().disc = Utf8Path(check.path);
    LOGR("launcher: disc %s, %s, title \"%s\"%s", Utf8Path(check.path).c_str(), StateName(check.state), check.title.c_str(),
         by_player ? "" : ", found");
    LoadDiscArt();
}

void Ui::LoadDiscArt() {
    disc_xbe_.clear();
    disc_files_.reset();
    if (disc_ && (disc_->state == DiscState::Ready || disc_->state == DiscState::OtherRelease)) {
        disc_files_ = std::make_unique<DiscFiles>(disc_->path);
        if (!disc_files_->Read(IMAGE_XBE, disc_xbe_)) disc_xbe_.clear();
#ifdef _WIN32
        void* window = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
        void* window = window_;
#endif
        SetWindowIcon(window, disc_xbe_);
    }
    disc_art_ = disc_files_ != nullptr;
    Rml::ReleaseTextures();
    const bool had_rules = disc_style_;
    Rml::SharedPtr<Rml::StyleSheetContainer> rules;
    std::string rcss;
    if (disc_files_ && doc_ && base_sheet_) {
        std::vector<uint8_t> file;
        if (launcher::ReadFile("disc.rcss", file)) rcss.assign(file.begin(), file.end());
        bool wanted = !rcss.empty();
        if (kGame.launcher && kGame.launcher->style) wanted = kGame.launcher->style(*disc_files_, rcss) && !rcss.empty();
        if (wanted) rules = Rml::Factory::InstanceStyleSheetString(rcss);
    }
    disc_style_ = rules != nullptr;
    if (doc_ && base_sheet_ && (had_rules || disc_style_)) {
        const Rml::StyleSheetContainer no_rules;
        doc_->SetStyleSheetContainer(base_sheet_->CombineStyleSheetContainer(rules ? *rules : no_rules));
        if (disc_style_) LOGR("launcher: disc style on, %zu bytes", rcss.size());
        else LOGR("launcher: disc style off");
    }
    for (const char* id : {"brand-art", "disc-art"})
        if (Rml::Element* e = doc_ ? doc_->GetElementById(id) : nullptr) e->SetClass("shown", disc_art_);
    if (doc_) {
        std::string title = disc_ ? DiscName(*disc_) : Narrow(kGame.title);
        doc_->GetElementById("brand-title")->SetInnerRML(Escape(title));
    }
}

bool Ui::DiscPicture(const std::string& name, Picture& out) const {
    if (name == "title_image") return DecodeTitleImage(disc_xbe_, out);
    if (kGame.launcher && kGame.launcher->picture && disc_files_)
        return kGame.launcher->picture(name.c_str(), *disc_files_, out) && out.width && out.height;
    return false;
}

bool Ui::PlayAllowed(std::string& why) const {
    if (!disc_) {
        why = "Choose the game disc first: its disc image, or the folder with its files.";
        return false;
    }
    switch (disc_->state) {
        case DiscState::Ready:
            why.clear();
            return true;
        case DiscState::OtherRelease:
            why = disc_->why;
            return true;
        default:
            why = disc_->why + " Choose another disc.";
            return false;
    }
}

void Ui::Play(bool confirmed) {
    std::string why;
    if (!PlayAllowed(why)) {
        LOGR("launcher: PLAY is off: %s", why.c_str());
        if (page_ != "home") ShowPage("home");
        SetFocus("disc", true);
        return;
    }
    if (disc_->state == DiscState::OtherRelease && !confirmed) {
        OpenDialog("Another release", disc_->why + " Start it anyway?",
                   {{"Start", [this] { Play(true); }}, {"Cancel", [] {}}});
        return;
    }
    Get().disc = Utf8Path(disc_->path);
    Save();
    LOGR("launcher: PLAY with %s", Utf8Path(disc_->path).c_str());
    LogSettings();
    if (!OpenGame(disc_->path, game_)) {
        OpenDialog("The disc did not open", "The game could not be read from " + Utf8Path(disc_->path) + ".",
                   {{"Back", [] {}}});
        return;
    }
    if (!GameCodeStale(game_)) {
        play_ = true;
        return;
    }
    LOGR("launcher: the game code is built first");
    building_ = true;
    delete_compiler_ = false;
    quit_after_stop_ = false;
    stop_asked_ = false;
    build_buttons_.clear();
    StartGameCode(game_);
    ShowPage("build");
    SetFocus(AppContents().empty() ? "build-delete" : "build-stop", false);
    UpdateBuild();
}

void Ui::UpdateBuild() {
    CodeProgress p = GameCodeProgress();
    if (p.state != CodeState::Running && !dialog_.empty()) CloseDialog();
    if (p.state == CodeState::Ready) {
        EndGameCode(delete_compiler_);
        building_ = false;
        if (quit_after_stop_) {
            quit_ = true;
        } else if (stop_asked_) {
            LOGR("launcher: the build was done before it could stop");
            ShowPage("home");
            FocusPageStart();
        } else {
            play_ = true;
        }
        return;
    }
    if (p.state == CodeState::Stopped) {
        EndGameCode(false);
        building_ = false;
        LOGR("launcher: the build was stopped");
        if (quit_after_stop_) quit_ = true;
        ShowPage("home");
        FocusPageStart();
        return;
    }
    bool failed = p.state == CodeState::Failed;
    doc_->GetElementById("build-title")->SetInnerRML(failed ? "Preparing the game failed" : "Preparing the game");
    doc_->GetElementById("build-stage")->SetInnerRML(
        Escape(failed ? "The details are in logs/compile.log beside the game." : p.stage + ". This happens once."));
    doc_->GetElementById("build-fill")->SetProperty("width", std::to_string(int(p.fraction * 100.0f)) + "%");
    doc_->GetElementById("build-percent")->SetInnerRML(failed ? "" : std::to_string(int(p.fraction * 100.0f)) + "%");
    doc_->GetElementById("build-left")->SetInnerRML(Escape(failed ? "" : p.time_left));
    doc_->GetElementById("build-failure")->SetInnerRML(
        Escape(p.log_tail.empty() ? p.failure : p.failure + "\n\n" + p.log_tail));
    std::string buttons;
    if (failed) {
        buttons = "<div class=\"button primary nav\" data-action=\"build-back\">Back</div>";
    } else {
        if (AppContents().empty())
            buttons = std::string("<div class=\"button check nav") + (delete_compiler_ ? " on" : "") +
                      "\" data-action=\"build-delete\"><span class=\"box\"></span><span>Delete the compiler files when done</span></div>";
        buttons += "<div class=\"button nav\" data-action=\"build-stop\">Stop</div>";
    }
    if (buttons != build_buttons_) {
        build_buttons_ = buttons;
        doc_->GetElementById("build-buttons")->SetInnerRML(buttons);
        if (failed && focus_ != "build-back") SetFocus("build-back", false);
        else SetFocus(focus_, false);
    }
}

void Ui::OpenDialog(const std::string& title, const std::string& text, std::vector<DialogButton> buttons,
                    size_t focus) {
    dialog_return_ = focus_;
    dialog_ = std::move(buttons);
    doc_->GetElementById("dialog-title")->SetInnerRML(Escape(title));
    doc_->GetElementById("dialog-text")->SetInnerRML(Escape(text));
    std::string rml;
    for (size_t i = 0; i < dialog_.size(); i++)
        rml += "<div class=\"button nav" + std::string(i == focus ? " primary" : "") + "\" data-action=\"dialog:" +
               std::to_string(i) + "\">" + Escape(dialog_[i].label) + "</div>";
    doc_->GetElementById("dialog-buttons")->SetInnerRML(rml);
    doc_->GetElementById("dialog")->SetClass("open", true);
    LOGR("launcher: dialog %s", title.c_str());
    SetFocus("dialog:" + std::to_string(focus), false);
}

void Ui::CloseDialog() {
    dialog_.clear();
    doc_->GetElementById("dialog")->SetClass("open", false);
    SetFocus(dialog_return_, false);
}

// Where the player starts to look for a disc: beside the chosen one, else beside the game. The program of an app is in
// a folder that Finder hides, so an app starts in the home folder.
fs::path Ui::BrowseStart() const {
    if (disc_) return disc_->path.parent_path();
    const char* home = AppContents().empty() ? nullptr : std::getenv("HOME");
    return home ? fs::path(home) : ExeDir();
}

void Ui::SystemBrowse(bool folder) {
    auto done = [](void* data, const char* const* list, int) {
        std::unique_ptr<std::shared_ptr<PickState>> state(static_cast<std::shared_ptr<PickState>*>(data));
        if (!list || !list[0]) return;
        std::lock_guard lock((*state)->lock);
        (*state)->path = PathFromUtf8(list[0]);
    };
    auto* data = new std::shared_ptr<PickState>(pick_);
    // with a slash at the end, because SDL opens the parent folder of a path without one
    std::string start = Utf8Path(BrowseStart() / "");
    if (folder) {
        SDL_ShowOpenFolderDialog(done, data, window_, start.c_str(), false);
    } else {
        static const SDL_DialogFileFilter kFilters[] = {{"Xbox disc image", "iso;xiso"}, {"Any file", "*"}};
        SDL_ShowOpenFileDialog(done, data, window_, kFilters, 2, start.c_str(), false);
    }
}

void Ui::Activate(const std::string& action, int dir) {
    if (action.empty()) return;
    LOGI("launcher: activate %s", action.c_str());
    if (action.rfind("dialog:", 0) == 0) {
        size_t i = std::stoul(action.substr(7));
        std::function<void()> act = i < dialog_.size() ? dialog_[i].act : nullptr;
        CloseDialog();
        if (act) act();
        return;
    }
    if (action.rfind("tab:", 0) == 0) {
        std::string tab = action.substr(4);
        if (tab == "home") ShowPage("home");
        else ShowTab(tab);
        if (device_ != Device::Mouse) FocusPageStart();
        return;
    }
    if (action.rfind("set:", 0) == 0) {
        SettingDef* def = Registry().Find(action.substr(4));
        if (!def || Locked(*def)) return;
        std::string from = def->get(), to = StepValue(*def, dir);
        if (def->set(to)) LOGR("launcher: %s %s -> %s", def->key.c_str(), from.c_str(), def->get().c_str());
        if (def->key == "audio_output") audio::SetOutputMode(Get().audio_output);
        Refresh();
        return;
    }
    if (action.rfind("preset:", 0) == 0) {
        size_t i = std::stoul(action.substr(7));
        if (i < Registry().presets.size()) {
            ApplyPreset(Registry().presets[i]);
            LOGR("launcher: preset %s", Registry().presets[i].name.c_str());
        }
        Refresh();
        return;
    }
    if (action == "play") {
        Play();
    } else if (action == "disc") {
        BuildDiscPage();
        ShowPage("disc");
        SetFocus(found_.empty() ? "browse-here" : "pick:0", true);
    } else if (action.rfind("pick:", 0) == 0) {
        size_t i = std::stoul(action.substr(5));
        if (i < found_.size()) ChooseDisc(found_[i], true);
        ShowPage("home");
        Refresh();
        FocusPageStart();
    } else if (action == "browse-file" || action == "browse-folder") {
        SystemBrowse(action == "browse-folder");
    } else if (action == "browse-here") {
        browse_roots_ = false;
        browse_dir_ = BrowseStart();
        BuildBrowse();
        ShowPage("browse");
        FocusPageStart();
    } else if (action == "browse-up") {
        fs::path parent = browse_dir_.parent_path();
        browse_roots_ = parent == browse_dir_ || parent.empty();
        if (!browse_roots_) browse_dir_ = parent;
        BuildBrowse();
        FocusPageStart();
    } else if (action == "browse-use") {
        ChooseDisc(CheckDisc(browse_dir_), true);
        ShowPage("home");
        Refresh();
        FocusPageStart();
    } else if (action.rfind("browse:", 0) == 0) {
        size_t i = std::stoul(action.substr(7));
        if (i >= browse_entries_.size()) return;
        auto [path, dir] = browse_entries_[i];
        if (dir) {
            browse_roots_ = false;
            browse_dir_ = path;
            BuildBrowse();
            FocusPageStart();
        } else {
            ChooseDisc(CheckDisc(path), true);
            ShowPage("home");
            Refresh();
            FocusPageStart();
        }
    } else if (action == "build-delete") {
        delete_compiler_ = !delete_compiler_;
        UpdateBuild();
    } else if (action == "build-stop") {
        Back();
    } else if (action == "build-back") {
        EndGameCode(false);
        building_ = false;
        ShowPage("home");
        FocusPageStart();
    }
}

void Ui::Back() {
    if (!dialog_.empty()) {
        std::function<void()> act = dialog_.back().act;
        CloseDialog();
        if (act) act();
        return;
    }
    if (building_) {
        if (GameCodeProgress().state == CodeState::Failed) {
            Activate("build-back");
            return;
        }
        OpenDialog("Stop preparing the game?", "What is done so far is kept, and the next PLAY carries on.",
                   {{"Stop",
                     [this] {
                         stop_asked_ = true;
                         StopGameCode();
                     }},
                    {"Keep going", [] {}}},
                   1);
        return;
    }
    if (page_ == "browse") {
        BuildDiscPage();
        ShowPage("disc");
        FocusPageStart();
    } else if (page_ == "disc") {
        ShowPage("home");
        SetFocus("disc", true);
    } else if (focus_.rfind("tab:", 0) != 0) {
        SetFocus(page_ == "settings" ? "tab:" + tab_ : "tab:home", true);
    } else if (page_ == "settings") {
        ShowPage("home");
        SetFocus("tab:home", true);
    }
}

void Ui::Do(Command command) {
    bool row = focus_.rfind("set:", 0) == 0;
    if (command == Command::Right && focus_.rfind("tab:", 0) == 0) {
        FocusPageStart();
        return;
    }
    switch (command) {
        case Command::Up:
            Move(0, -1);
            break;
        case Command::Down:
            Move(0, 1);
            break;
        case Command::Left:
            if (row) Activate(focus_, -1);
            else Move(-1, 0);
            break;
        case Command::Right:
            if (row) Activate(focus_, 1);
            else Move(1, 0);
            break;
        case Command::Select:
            Activate(focus_);
            break;
        case Command::Back:
            Back();
            break;
        case Command::PrevTab:
            StepTab(-1);
            break;
        case Command::NextTab:
            StepTab(1);
            break;
        case Command::Play:
            if (dialog_.empty() && !building_) Play();
            break;
        case Command::Default:
            if (row)
                if (SettingDef* def = Registry().Find(focus_.substr(4));
                    def && !Locked(*def)) {
                    def->set(def->fallback);
                    LOGR("launcher: %s back to %s", def->key.c_str(), def->fallback.c_str());
                    Refresh();
                }
            break;
    }
}

void Ui::OnKey(const SDL_KeyboardEvent& key) {
    if (!key.down) return;
    if (device_ != Device::Keyboard) {
        device_ = Device::Keyboard;
        UpdateHints();
    }
    switch (key.key) {
        case SDLK_UP:
        case SDLK_W:
            Do(Command::Up);
            break;
        case SDLK_DOWN:
        case SDLK_S:
            Do(Command::Down);
            break;
        case SDLK_LEFT:
        case SDLK_A:
            Do(Command::Left);
            break;
        case SDLK_RIGHT:
        case SDLK_D:
            Do(Command::Right);
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            if (!key.repeat) Do(Command::Select);
            break;
        case SDLK_ESCAPE:
        case SDLK_BACKSPACE:
            if (!key.repeat) Do(Command::Back);
            break;
        case SDLK_Q:
        case SDLK_PAGEUP:
            Do(Command::PrevTab);
            break;
        case SDLK_E:
        case SDLK_PAGEDOWN:
            Do(Command::NextTab);
            break;
        case SDLK_TAB:
            Do((key.mod & SDL_KMOD_SHIFT) ? Command::PrevTab : Command::NextTab);
            break;
        case SDLK_P:
            if (!key.repeat) Do(Command::Play);
            break;
        case SDLK_R:
            if (!key.repeat) Do(Command::Default);
            break;
        default:
            break;
    }
}

void Ui::OnPadButton(const SDL_GamepadButtonEvent& button) {
    if (SDL_Gamepad* pad = SDL_GetGamepadFromID(button.which)) pad_type_ = SDL_GetGamepadType(pad);
    if (device_ != Device::Pad) device_ = Device::Pad;
    UpdateHints();
    std::optional<Command> command;
    switch (button.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP:
            command = Command::Up;
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
            command = Command::Down;
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
            command = Command::Left;
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
            command = Command::Right;
            break;
        case SDL_GAMEPAD_BUTTON_SOUTH:
            command = Command::Select;
            break;
        case SDL_GAMEPAD_BUTTON_EAST:
            command = Command::Back;
            break;
        case SDL_GAMEPAD_BUTTON_NORTH:
            command = Command::Default;
            break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
            command = Command::PrevTab;
            break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
            command = Command::NextTab;
            break;
        case SDL_GAMEPAD_BUTTON_START:
            command = Command::Play;
            break;
        default:
            break;
    }
    if (!command) return;
    bool direction = *command == Command::Up || *command == Command::Down || *command == Command::Left ||
                     *command == Command::Right;
    if (!button.down) {
        if (held_ == command) held_.reset();
        return;
    }
    if (direction) {
        held_ = command;
        held_next_ = SDL_GetTicks() + kRepeatDelayMs;
    }
    Do(*command);
}

void Ui::Repeat(uint64_t now) {
    if (held_ && now >= held_next_) {
        held_next_ = now + kRepeatMs;
        Do(*held_);
    }
    std::optional<Command> stick;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count && !stick; i++) {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
            if (!pad) continue;
            int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
            constexpr int kDead = 20000;
            if (std::abs(x) > std::abs(y) && std::abs(x) > kDead) stick = x < 0 ? Command::Left : Command::Right;
            else if (std::abs(y) > kDead) stick = y < 0 ? Command::Up : Command::Down;
        }
        SDL_free(ids);
    }
    if (stick != stick_) {
        stick_ = stick;
        if (stick) {
            device_ = Device::Pad;
            stick_next_ = now + kRepeatDelayMs;
            Do(*stick);
        }
    } else if (stick && now >= stick_next_) {
        stick_next_ = now + kRepeatMs;
        Do(*stick);
    }
}

void Ui::ProcessEvent(Rml::Event& event) {
    Rml::Element* target = event.GetTargetElement();
    Rml::Element* nav = target;
    while (nav && !nav->IsClassSet("nav")) nav = nav->GetParentNode();
    if (!nav) return;
    std::string action = nav->GetAttribute<Rml::String>("data-action", "");
    if (Find(action) != nav) return;
    if (event.GetId() == Rml::EventId::Mouseover) {
        if (device_ == Device::Mouse && action != focus_) SetFocus(action, false, true);
        return;
    }
    if (event.GetId() != Rml::EventId::Click) return;
    device_ = Device::Mouse;
    int dir = 1;
    for (Rml::Element* e = target; e && e != nav; e = e->GetParentNode())
        if (e->IsClassSet("left")) dir = -1;
    SetFocus(action, false, true);
    Activate(action, dir);
}

std::string Ui::Query(const std::string& what) {
    if (what == "focus") return focus_;
    if (what == "page") return page_ == "settings" ? "settings:" + tab_ : page_;
    if (what == "preset") {
        const Preset* p = CurrentPreset();
        return p ? p->name : "Custom";
    }
    if (what == "play") {
        std::string why;
        return PlayAllowed(why) ? "on" : "off";
    }
    if (what == "play-why") {
        std::string why;
        PlayAllowed(why);
        return why;
    }
    if (what == "disc") return disc_ ? Utf8Path(disc_->path) : "";
    if (what == "disc-state") return disc_ ? StateName(disc_->state) : "none";
    if (what == "dialog") return dialog_.empty() ? "closed" : "open";
    if (what == "build") return CodeStateName(GameCodeProgress().state);
    if (what == "device") return device_ == Device::Pad ? "pad" : device_ == Device::Mouse ? "mouse" : "keyboard";
    if (what == "style") return disc_style_ ? "disc" : "none";
    if (what.rfind("picture:", 0) == 0) {
        Picture picture;
        if (!DiscPicture(what.substr(8), picture)) return "none";
        return std::to_string(picture.width) + "x" + std::to_string(picture.height);
    }
    if (what.rfind("setting:", 0) == 0)
        if (const SettingDef* def = Registry().Find(what.substr(8))) return def->get();
    return "?";
}

void Ui::Render() {
    context_->Update();
    render_->BeginFrame();
    context_->Render();
    if (!shot_.empty()) {
        if (SDL_Surface* raw = SDL_RenderReadPixels(renderer_, nullptr)) {
            if (SDL_Surface* rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32)) {
                Picture picture;
                picture.width = uint32_t(rgba->w);
                picture.height = uint32_t(rgba->h);
                picture.rgba.resize(size_t(rgba->w) * size_t(rgba->h) * 4);
                for (int y = 0; y < rgba->h; y++)
                    std::memcpy(picture.rgba.data() + size_t(y) * size_t(rgba->w) * 4,
                                static_cast<uint8_t*>(rgba->pixels) + size_t(y) * size_t(rgba->pitch), size_t(rgba->w) * 4);
                for (size_t i = 3; i < picture.rgba.size(); i += 4) picture.rgba[i] = 255;
                bool saved = launcher::SavePng(shot_, picture);
                LOGR("launcher: shot %s %s", app::Utf8Path(shot_).c_str(), saved ? "saved" : "failed");
                SDL_DestroySurface(rgba);
            }
            SDL_DestroySurface(raw);
        }
        shot_.clear();
    }
    SDL_RenderPresent(renderer_);
}

LaunchResult Ui::Run(launcher::Script* script) {
    launcher::ScriptHost host;
    host.query = [this](const std::string& what) { return Query(what); };
    host.center = [this](const std::string& id, float& x, float& y) {
        Rml::Element* e = doc_->GetElementById(id);
        if (!e) e = Find(id);
        if (!e) return false;
        Rml::Vector2f at = e->GetAbsoluteOffset(Rml::BoxArea::Border) + e->GetBox().GetSize(Rml::BoxArea::Border) * 0.5f;
        Rml::Vector2i size = context_->GetDimensions();
        x = at.x * kLayoutWidth / float(size.x);
        y = at.y * kLayoutHeight / float(size.y);
        return true;
    };
    host.shot = [this](const fs::path& file) { shot_ = file; };
    host.disc = [this](const std::string& path) {
        if (path == "none") {
            disc_.reset();
            Get().disc.clear();
            LoadDiscArt();
        } else {
            ChooseDisc(CheckDisc(PathFromUtf8(path)), true);
        }
        Refresh();
    };
    host.quit = [this] { quit_ = true; };
    SDL_ShowWindow(window_);
    SDL_RaiseWindow(window_);
    while (!quit_ && !play_) {
        SDL_Event e;
        bool any = SDL_WaitEventTimeout(&e, 16);
        while (any) {
            switch (e.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    if (building_ && GameCodeProgress().state == CodeState::Running) {
                        quit_after_stop_ = true;
                        stop_asked_ = true;
                        StopGameCode();
                    } else {
                        quit_ = true;
                    }
                    break;
                case SDL_EVENT_KEY_DOWN:
                case SDL_EVENT_KEY_UP:
                    OnKey(e.key);
                    break;
                case SDL_EVENT_GAMEPAD_ADDED:
                case SDL_EVENT_GAMEPAD_REMOVED:
                    input::OnEvent(e);
                    break;
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                case SDL_EVENT_GAMEPAD_BUTTON_UP:
                    OnPadButton(e.gbutton);
                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    if (std::abs(e.motion.xrel) + std::abs(e.motion.yrel) > 0.0f || script) {
                        if (device_ != Device::Mouse) {
                            device_ = Device::Mouse;
                            UpdateHints();
                        }
                    }
                    RmlSDL::InputEventHandler(context_, window_, e);
                    break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP:
                case SDL_EVENT_MOUSE_WHEEL:
                    device_ = Device::Mouse;
                    RmlSDL::InputEventHandler(context_, window_, e);
                    break;
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    Resize();
                    break;
                case SDL_EVENT_DROP_FILE:
                    if (!building_ && e.drop.data) {
                        ChooseDisc(CheckDisc(PathFromUtf8(e.drop.data)), true);
                        ShowPage("home");
                        Refresh();
                        FocusPageStart();
                    }
                    break;
                default:
                    break;
            }
            any = SDL_PollEvent(&e);
        }
        uint64_t now = SDL_GetTicks();
        Repeat(now);
#ifndef _WIN32
        input::Tick();
#endif
        {
            std::optional<fs::path> picked;
            {
                std::lock_guard lock(pick_->lock);
                picked.swap(pick_->path);
            }
            if (picked && !building_) {
                ChooseDisc(CheckDisc(*picked), true);
                ShowPage("home");
                Refresh();
                FocusPageStart();
            }
        }
        if (building_) UpdateBuild();
        if (script) script->Tick(window_, host);
        Render();
    }
    if (building_) {
        StopGameCode();
        EndGameCode(false);
    }
    Save();
    if (script) LOGR("launcher-script: finished with %d failures", script->Failures());
    return play_ ? LaunchResult::Play : LaunchResult::Quit;
}

void Ui::Close() {
    if (doc_) doc_->Close();
    if (context_) Rml::RemoveContext("launcher");
    base_sheet_.reset();
    Rml::Shutdown();
    context_ = nullptr;
    doc_ = nullptr;
}

}  // namespace

LaunchResult RunLauncher(GameFiles& game, bool relaunched) {
    const std::vector<std::string>& args = Arguments();
    std::string script_file = ArgumentValue("--launcher-script").value_or(std::string());
    if (const char* env = std::getenv("XBE_LAUNCHER_SCRIPT"); script_file.empty() && env) script_file = env;
    bool forced = !script_file.empty() || std::find(args.begin(), args.end(), "--launcher") != args.end();
    if (relaunched || Instance() > 0 || GivenDisc()) return LaunchResult::Skipped;
    bool wanted = kGame.launcher && !Get().skip_launcher && !diag::UnattendedStart();
    input::Init();
    if (!forced && !wanted) {
        if (!kGame.launcher || diag::UnattendedStart()) return LaunchResult::Skipped;
        bool shift = ShiftHeld(), back = BackHeldOnController();
        if (!shift && !back) return LaunchResult::Skipped;
        LOGR("launcher: shown because %s was held at the start", shift ? "Shift" : "Back");
    }
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        LOGE("launcher: SDL video failed to start: %s", SDL_GetError());
        return LaunchResult::Skipped;
    }
    std::unique_ptr<launcher::Script> script;
    if (!script_file.empty()) {
        script = std::make_unique<launcher::Script>();
        if (!script->Load(PathFromUtf8(script_file))) {
            LOGE("launcher: no script at %s", script_file.c_str());
            script.reset();
        } else {
            script->Attach();
        }
    }
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    SDL_Rect usable{0, 0, 1280, 720};
    SDL_GetDisplayUsableBounds(display, &usable);
    float scale = std::max(SDL_GetDisplayContentScale(display), 1.0f);
    int w = int(kLayoutWidth), h = int(kLayoutHeight);
    if (!script) {
        float fit = std::min({scale, float(usable.w) * 0.9f / kLayoutWidth, float(usable.h) * 0.9f / kLayoutHeight});
        w = int(kLayoutWidth * std::max(fit, 0.5f));
        h = int(kLayoutHeight * std::max(fit, 0.5f));
    }
    std::string title = Narrow(kGame.title);
    SDL_Window* window = SDL_CreateWindow(title.c_str(), w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (!renderer) {
        LOGE("launcher: no window or renderer: %s", SDL_GetError());
        if (window) SDL_DestroyWindow(window);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return LaunchResult::Skipped;
    }
    SDL_SetWindowMinimumSize(window, 640, 360);
    SDL_SetRenderVSync(renderer, 1);
    LOGR("launcher: open, %dx%d, %s renderer%s", w, h, SDL_GetRendererName(renderer), script ? ", script mode" : "");
    LaunchResult result = LaunchResult::Quit;
    {
        Ui ui(game, window, renderer);
        if (ui.Open()) result = ui.Run(script.get());
        else LOGE("launcher: the page did not load");
        ui.Close();
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    LOGR("launcher: %s", result == LaunchResult::Play ? "PLAY" : "closed");
    return result;
}

}  // namespace app
