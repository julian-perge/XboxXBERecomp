#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace app {

enum class SettingKind : uint32_t { Toggle, Choice, Number, Size, Text, Path };

struct SettingChoice {
    std::string value;
    std::string label;
};

// Where the launcher shows a setting. A setting with no tab is kept in the settings file only.
struct SettingPlace {
    std::string tab;
    std::string group;
    std::string label;
    std::string help;
};

// One setting: its key in settings.toml, its page in the launcher and the variable it is bound to. The launcher builds
// its pages from these, and app::Load and app::Save read and write the file through them. Values pass as text: "true"
// or "false" for a Toggle, the number in decimal, the choice's value, "<width>x<height>" or "desktop" for a Size.
struct SettingDef {
    std::string key;
    SettingPlace place;
    SettingKind kind = SettingKind::Toggle;
    // Choice: every value. Number: the values a step in the launcher goes through, with the label of each.
    std::vector<SettingChoice> choices;
    int64_t min = 0, max = 0, step = 1;
    std::string unit;
    bool in_file = true;
    // A Choice the file keeps as a number.
    bool numeric = false;
    std::function<std::string()> get;
    // False when the text is no value of this setting, which then keeps its value.
    std::function<bool(const std::string&)> set;
    // The value at registration.
    std::string fallback;
    // Empty when the player can change it. Else the reason the launcher shows with the locked row.
    std::function<std::string()> locked;
};

// A preset sets many settings at once. The launcher shows the first preset whose values all match, and "Custom" when
// none does.
struct Preset {
    std::string name;
    std::string help;
    std::vector<std::pair<std::string, std::string>> values;
};

class SettingList {
public:
    std::vector<SettingDef> settings;
    // The launcher's settings pages, in order.
    std::vector<std::string> tabs;
    std::vector<Preset> presets;

    // Takes the place given and the value it has now as its fallback. A new tab goes before the "Launcher" tab.
    SettingDef& Add(SettingDef def, SettingPlace place = {});
    SettingDef* Find(std::string_view key);
    Preset* FindPreset(std::string_view name);
    // Adds the preset, or adds its values to the preset of that name.
    Preset& AddPreset(Preset preset);
    // A setting the game no longer wants on a page: it stays in the file.
    void Hide(std::string_view key);
};

SettingList& Registry();

SettingDef Toggle(std::string key, bool& value);
SettingDef Number(std::string key, uint32_t& value, int64_t min, int64_t max, int64_t step = 1);
SettingDef ChoiceOf(std::string key, std::vector<SettingChoice> choices, std::function<uint32_t()> get,
                    std::function<void(uint32_t)> set);
SettingDef Choice(std::string key, uint32_t& index, std::vector<SettingChoice> choices);
SettingDef NumberChoice(std::string key, uint32_t& value, std::vector<SettingChoice> choices);
SettingDef Text(std::string key, std::string& value);
SettingDef Path(std::string key, std::string& value);
template <class Enum>
SettingDef Choice(std::string key, Enum& value, std::vector<SettingChoice> choices) {
    return ChoiceOf(
        std::move(key), std::move(choices), [&value] { return uint32_t(value); }, [&value](uint32_t i) { value = Enum(i); });
}

std::string ValueLabel(const SettingDef& def, const std::string& value);
std::string StepValue(const SettingDef& def, int dir);
const Preset* CurrentPreset();
void ApplyPreset(const Preset& preset);
bool Locked(const SettingDef& def);
bool PresetMatches(const Preset& preset);

}  // namespace app
