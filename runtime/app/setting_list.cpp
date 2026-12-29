#include "app/setting_list.h"

#include <algorithm>
#include <cctype>
#include <charconv>

#include "app/app.h"
#include "audio/audio.h"

namespace app {

namespace {

bool SameText(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
}

bool ParseInt(std::string_view text, int64_t& out) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc() && end == text.data() + text.size();
}

bool ParseSize(std::string_view text, uint32_t& width, uint32_t& height) {
    if (SameText(text, "desktop")) {
        width = height = 0;
        return true;
    }
    size_t x = text.find('x');
    int64_t w = 0, h = 0;
    if (x == std::string_view::npos || !ParseInt(text.substr(0, x), w) || !ParseInt(text.substr(x + 1), h)) return false;
    if (w < 320 || h < 200 || w > 16384 || h > 16384) return false;
    width = uint32_t(w);
    height = uint32_t(h);
    return true;
}

std::string SizeText(uint32_t width, uint32_t height) {
    return width && height ? std::to_string(width) + "x" + std::to_string(height) : "desktop";
}

std::string OnWindowsOnly(const char* what) {
#ifdef _WIN32
    (void)what;
    return {};
#else
    return std::string(what) + " on Windows only.";
#endif
}

void AddSdkSettings(SettingList& l) {
    Settings& s = Get();
    l.tabs = {"Display", "Graphics", "Audio", "Launcher"};

    l.Add(Choice("display_mode", s.display_mode,
                 {{"fullscreen", "Fullscreen"}, {"borderless", "Borderless window"}, {"windowed", "Window"}}),
          {"Display", "Screen", "Display mode",
           "Fullscreen changes the display's mode to the resolution below. A borderless window covers the screen at "
           "its own resolution. A window takes the resolution below as its size."});
    SettingDef resolution;
    resolution.key = "resolution";
    resolution.kind = SettingKind::Size;
    resolution.in_file = false;
    resolution.choices = {{"desktop", "Desktop"},  {"3840x2160", "3840 x 2160"}, {"2560x1440", "2560 x 1440"},
                          {"1920x1080", "1920 x 1080"}, {"1600x900", "1600 x 900"},   {"1280x800", "1280 x 800"},
                          {"1280x720", "1280 x 720"}};
    resolution.get = [&s] { return SizeText(s.width, s.height); };
    resolution.set = [&s](const std::string& text) { return ParseSize(text, s.width, s.height); };
    l.Add(std::move(resolution),
          {"Display", "Screen", "Resolution",
           "Desktop keeps the display's own resolution. The others are the sizes the display offers."});
    l.Add(Number("width", s.width, 0, 16384));
    l.Add(Number("height", s.height, 0, 16384));
    SettingDef render = Number("render_percent", s.render_percent, 25, 400, 25);
    render.unit = "%";
    l.Add(std::move(render), {"Graphics", "Picture", "Render scale",
                              "The game draws at this part of the output's height. Above 100% it draws more pixels "
                              "and shrinks them, which smooths edges and costs speed."});
    SettingDef fps = Number("fps_cap", s.fps_cap, 0, 1000);
    fps.choices = {{"0", "Unlimited"}, {"1", "Display refresh rate"}, {"30", "30 fps"},   {"60", "60 fps"},
                   {"75", "75 fps"},   {"90", "90 fps"},              {"120", "120 fps"}, {"144", "144 fps"},
                   {"165", "165 fps"}, {"240", "240 fps"}};
    l.Add(std::move(fps), {"Display", "Frame rate", "Frame rate cap",
                           "The most frames the game draws in a second. The original console ran these games at "
                           "60 or less."});
    l.Add(Toggle("vsync", s.vsync), {"Display", "Frame rate", "Vertical sync",
                                     "Waits for the display before each frame. It stops tearing and can add a "
                                     "little input delay."});
    SettingDef aniso = Number("anisotropic_filtering", s.aniso, 0, 16);
    aniso.choices = {{"0", "As the game asks"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "16x"}};
    l.Add(std::move(aniso), {"Graphics", "Picture", "Anisotropic filtering",
                             "Keeps textures sharp on surfaces seen at a slant, such as floors and roads."});
#ifdef _WIN32
    SettingPlace renderer_place{"Graphics", "Renderer", "Renderer",
                                "What draws the game. One that fails to start gives way to the others."};
#else
    SettingPlace renderer_place;
#endif
    l.Add(Choice("renderer", s.renderer, {{"d3d11", "Direct3D 11"}, {"d3d12", "Direct3D 12"}, {"vulkan", "Vulkan"}}),
          renderer_place);
    l.Add(Toggle("custom_textures", s.custom_textures),
          {"Graphics", "Textures", "Texture packs",
           "Pictures in textures/replacement beside the game replace the game's own textures."})
        .locked = [] { return OnWindowsOnly("Texture packs work"); };
    l.Add(Toggle("dump_textures", s.dump_textures),
          {"Graphics", "Textures", "Save textures",
           "Saves each texture the game loads into textures/dumps, to make a texture pack from."})
        .locked = [] { return OnWindowsOnly("Saving textures works"); };
    l.Add(NumberChoice("texture_dump_format", s.texture_dump_format, {{"0", "PNG"}, {"1", "DDS"}}),
          {"Graphics", "Textures", "Saved texture format", "The file type of the saved textures."})
        .locked = [] { return OnWindowsOnly("Saving textures works"); };
    l.Add(Text("join_ip", s.join_ip));
#ifdef _WIN32
    l.Add(NumberChoice("audio_output", s.audio_output,
                       {{"0", "Automatic"}, {"1", "Stereo"}, {"2", "5.1 surround"}, {"3", "Mono"}}),
          {"Audio", "Output", "Speakers",
           "Automatic follows the output device. Surround plays the game's 5.1 mix where the game has one."});
#else
    l.Add(NumberChoice("audio_output", s.audio_output, {{"0", "Stereo"}, {"3", "Mono"}}),
          {"Audio", "Output", "Speakers",
           "Mono plays the same sound on both speakers. 5.1 surround works on Windows only."});
#endif
    std::vector<SettingChoice> aspects;
    constexpr const char* kAspectLabels[] = {"Automatic", "4:3", "16:9", "16:10", "21:9", "32:9"};
    for (size_t i = 0; i < std::size(kAspectNames); i++) aspects.push_back({kAspectNames[i], kAspectLabels[i]});
    l.Add(Choice("aspect_ratio", s.aspect_ratio, std::move(aspects)),
          {"Display", "Picture shape", "Aspect ratio",
           "The shape the game draws for. Automatic takes the window's shape. 4:3 is the picture of a TV of the time. "
           "Black bars fill what the picture does not."});
    l.Add(Toggle("ultrawide", s.ultrawide),
          {"Display", "Picture shape", "Ultrawide",
           "On a shape wider than 16:9 the game shows more of the world at the sides instead of black bars."})
        .locked = [] { return kGame.hor_plus ? std::string() : std::string("This game does not draw a wider view yet."); };
    l.Add(Choice("hdr", s.hdr, {{"off", "Off"}, {"auto", "When Windows is in HDR"}, {"on", "On"}}),
          {"Display", "HDR", "HDR output",
           "Shows the game in HDR10 with the Direct3D 12 renderer. The game itself is not HDR: this sets how bright "
           "its white is."})
        .locked = [] { return OnWindowsOnly("HDR output works"); };
    SettingDef white = Number("hdr_paper_white", s.hdr_paper_white, 80, 480, 10);
    white.unit = " nits";
    l.Add(std::move(white), {"Display", "HDR", "HDR white", "How bright the game's white is in HDR."}).locked = [] {
        return OnWindowsOnly("HDR output works");
    };
    SettingDef peak = Number("hdr_peak", s.hdr_peak, 0, 10000, 100);
    peak.unit = " nits";
    peak.choices = {{"0", "Display maximum"}, {"400", "400 nits"},   {"600", "600 nits"},  {"1000", "1000 nits"},
                    {"1500", "1500 nits"},    {"2000", "2000 nits"}, {"4000", "4000 nits"}};
    l.Add(std::move(peak), {"Display", "HDR", "HDR peak", "Nothing in the picture is brighter than this."}).locked =
        [] { return OnWindowsOnly("HDR output works"); };
    l.Add(Toggle("skip_launcher", s.skip_launcher),
          {"Launcher", "Start", "Skip the launcher",
           "The next start goes straight into the game. Hold Shift, or Back on a controller, while the game starts "
           "to see the launcher again."});
    l.Add(Path("disc", s.disc));

    l.AddPreset({"Recommended",
                 "A borderless window at the desktop's resolution, sharp textures and the picture shape of the screen.",
                 {{"display_mode", "borderless"},
                  {"resolution", "desktop"},
                  {"render_percent", "100"},
                  {"fps_cap", "60"},
                  {"vsync", "true"},
                  {"anisotropic_filtering", "16"},
                  {"aspect_ratio", "auto"},
                  {"ultrawide", "true"},
                  {"custom_textures", "true"}}});
    l.AddPreset({"Original Xbox",
                 "The picture as a TV of the time showed it: 4:3, textures filtered as the game asks, no texture packs.",
                 {{"render_percent", "100"},
                  {"fps_cap", "60"},
                  {"vsync", "true"},
                  {"anisotropic_filtering", "0"},
                  {"aspect_ratio", "4:3"},
                  {"ultrawide", "false"},
                  {"custom_textures", "false"},
                  {"hdr", "off"}}});
    l.AddPreset({"Steam Deck",
                 "Fullscreen at the Deck's 1280 x 800 and 60 frames a second, light on the battery.",
                 {{"display_mode", "fullscreen"},
                  {"resolution", "1280x800"},
                  {"render_percent", "100"},
                  {"fps_cap", "60"},
                  {"vsync", "true"},
                  {"anisotropic_filtering", "4"},
                  {"aspect_ratio", "auto"},
                  {"hdr", "off"}}});
}

}  // namespace

SettingDef& SettingList::Add(SettingDef def, SettingPlace place) {
    if (!place.tab.empty() || !place.label.empty()) def.place = std::move(place);
    if (def.get) def.fallback = def.get();
    const std::string& tab = def.place.tab;
    if (!tab.empty() && std::find(tabs.begin(), tabs.end(), tab) == tabs.end()) {
        auto at = std::find(tabs.begin(), tabs.end(), "Launcher");
        tabs.insert(at, tab);
    }
    settings.push_back(std::move(def));
    return settings.back();
}

SettingDef* SettingList::Find(std::string_view key) {
    for (SettingDef& def : settings)
        if (def.key == key) return &def;
    return nullptr;
}

Preset* SettingList::FindPreset(std::string_view name) {
    for (Preset& preset : presets)
        if (preset.name == name) return &preset;
    return nullptr;
}

Preset& SettingList::AddPreset(Preset preset) {
    if (Preset* had = FindPreset(preset.name)) {
        for (auto& [key, value] : preset.values) {
            auto same = [&](const auto& kv) { return kv.first == key; };
            auto it = std::find_if(had->values.begin(), had->values.end(), same);
            if (it != had->values.end()) it->second = value;
            else had->values.emplace_back(key, value);
        }
        if (!preset.help.empty()) had->help = preset.help;
        return *had;
    }
    presets.push_back(std::move(preset));
    return presets.back();
}

void SettingList::Hide(std::string_view key) {
    if (SettingDef* def = Find(key)) def->place = {};
}

SettingList& Registry() {
    static SettingList list = [] {
        SettingList l;
        AddSdkSettings(l);
        for (const Option& o : kGame.options)
            l.Add(o.flag ? Toggle(o.key, *o.flag) : Number(o.key, *o.value, 0, UINT32_MAX));
        if (kGame.launcher && kGame.launcher->settings) kGame.launcher->settings(l);
#ifdef __APPLE__
        // only now, because a game adds its own values to the presets of the SDK
        std::erase_if(l.presets, [](const Preset& preset) { return preset.name == "Steam Deck"; });
#endif
        return l;
    }();
    return list;
}

SettingDef Toggle(std::string key, bool& value) {
    SettingDef def;
    def.key = std::move(key);
    def.kind = SettingKind::Toggle;
    def.get = [&value] { return std::string(value ? "true" : "false"); };
    def.set = [&value](const std::string& text) {
        auto any = [&](std::initializer_list<const char*> words) {
            return std::any_of(words.begin(), words.end(), [&](const char* w) { return SameText(text, w); });
        };
        bool on = any({"true", "1", "on", "yes"});
        if (!on && !any({"false", "0", "off", "no"})) return false;
        value = on;
        return true;
    };
    return def;
}

SettingDef Number(std::string key, uint32_t& value, int64_t min, int64_t max, int64_t step) {
    SettingDef def;
    def.key = std::move(key);
    def.kind = SettingKind::Number;
    def.min = min;
    def.max = max;
    def.step = std::max<int64_t>(step, 1);
    def.get = [&value] { return std::to_string(value); };
    def.set = [&value, min, max](const std::string& text) {
        int64_t n = 0;
        if (!ParseInt(text, n)) return false;
        value = uint32_t(std::clamp(n, min, max));
        return true;
    };
    return def;
}

SettingDef ChoiceOf(std::string key, std::vector<SettingChoice> choices, std::function<uint32_t()> get,
                    std::function<void(uint32_t)> set) {
    SettingDef def;
    def.key = std::move(key);
    def.kind = SettingKind::Choice;
    def.choices = std::move(choices);
    std::vector<std::string> values;
    for (const SettingChoice& c : def.choices) values.push_back(c.value);
    def.get = [values, get] {
        uint32_t i = get();
        return i < values.size() ? values[i] : std::string();
    };
    def.set = [values, set](const std::string& text) {
        for (uint32_t i = 0; i < values.size(); i++)
            if (SameText(values[i], text)) {
                set(i);
                return true;
            }
        return false;
    };
    return def;
}

SettingDef Choice(std::string key, uint32_t& index, std::vector<SettingChoice> choices) {
    return ChoiceOf(
        std::move(key), std::move(choices), [&index] { return index; }, [&index](uint32_t i) { index = i; });
}

SettingDef NumberChoice(std::string key, uint32_t& value, std::vector<SettingChoice> choices) {
    SettingDef def;
    def.key = std::move(key);
    def.kind = SettingKind::Choice;
    def.numeric = true;
    def.choices = std::move(choices);
    std::vector<std::string> values;
    for (const SettingChoice& c : def.choices) values.push_back(c.value);
    def.get = [&value] { return std::to_string(value); };
    def.set = [&value, values](const std::string& text) {
        int64_t n = 0;
        if (!ParseInt(text, n) || std::find(values.begin(), values.end(), std::to_string(n)) == values.end())
            return false;
        value = uint32_t(n);
        return true;
    };
    return def;
}

SettingDef Text(std::string key, std::string& value) {
    SettingDef def;
    def.key = std::move(key);
    def.kind = SettingKind::Text;
    def.get = [&value] { return value; };
    def.set = [&value](const std::string& text) {
        value = text;
        return true;
    };
    return def;
}

SettingDef Path(std::string key, std::string& value) {
    SettingDef def = Text(std::move(key), value);
    def.kind = SettingKind::Path;
    return def;
}

std::string ValueLabel(const SettingDef& def, const std::string& value) {
    if (def.kind == SettingKind::Toggle) return value == "true" ? "On" : "Off";
    for (const SettingChoice& c : def.choices)
        if (c.value == value) return c.label;
    if (def.kind == SettingKind::Number) return value + def.unit;
    if (def.kind == SettingKind::Size) {
        uint32_t w = 0, h = 0;
        if (ParseSize(value, w, h) && w) return std::to_string(w) + " x " + std::to_string(h);
    }
    return value;
}

std::string StepValue(const SettingDef& def, int dir) {
    std::string now = def.get ? def.get() : std::string();
    switch (def.kind) {
        case SettingKind::Toggle:
            return now == "true" ? "false" : "true";
        case SettingKind::Choice:
        case SettingKind::Size: {
            if (def.choices.empty()) return now;
            int n = int(def.choices.size()), at = -1;
            for (int i = 0; i < n; i++)
                if (def.choices[i].value == now) at = i;
            if (at < 0) return def.choices[dir > 0 ? 0 : n - 1].value;
            return def.choices[size_t(((at + dir) % n + n) % n)].value;
        }
        case SettingKind::Number: {
            int64_t value = 0;
            ParseInt(now, value);
            if (!def.choices.empty()) {
                std::vector<int64_t> stops;
                for (const SettingChoice& c : def.choices) {
                    int64_t stop = 0;
                    if (ParseInt(c.value, stop)) stops.push_back(stop);
                }
                if (dir > 0) {
                    for (int64_t stop : stops)
                        if (stop > value) return std::to_string(stop);
                    return std::to_string(stops.empty() ? value : stops.back());
                }
                for (auto it = stops.rbegin(); it != stops.rend(); ++it)
                    if (*it < value) return std::to_string(*it);
                return std::to_string(stops.empty() ? value : stops.front());
            }
            int64_t next = (value - def.min) / def.step * def.step + def.min + (dir > 0 ? def.step : 0);
            if (dir < 0 && next == value) next -= def.step;
            return std::to_string(std::clamp(next, def.min, def.max));
        }
        default:
            return now;
    }
}

bool Locked(const SettingDef& def) { return def.locked && !def.locked().empty(); }

bool PresetMatches(const Preset& preset) {
    SettingList& list = Registry();
    for (auto& [key, value] : preset.values) {
        SettingDef* def = list.Find(key);
        if (def && def->get && !Locked(*def) && def->get() != value) return false;
    }
    return true;
}

const Preset* CurrentPreset() {
    for (const Preset& preset : Registry().presets)
        if (PresetMatches(preset)) return &preset;
    return nullptr;
}

void ApplyPreset(const Preset& preset) {
    SettingList& list = Registry();
    for (auto& [key, value] : preset.values)
        if (SettingDef* def = list.Find(key); def && def->set && !Locked(*def))
            def->set(value);
    audio::SetOutputMode(Get().audio_output);
}

}  // namespace app
