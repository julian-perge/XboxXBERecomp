#include <iostream>

#include "app/app.h"
#include "app/platform.h"
#include "app/setting_list.h"
#include "audio/audio.h"
#include "core/log.h"
#include "gpu/backend.h"

void logx::Write(Level, const char*, ...) {}
static uint32_t g_output = 0;
void audio::SetOutputMode(uint32_t mode) { g_output = mode; }
#ifdef _WIN32
bool gpu::D3D12Supported() { return false; }
void* app::Window() { return nullptr; }
#else
app::platform::Size app::platform::DesktopSize() { return {}; }
app::platform::Size app::platform::ClientSize() { return {}; }
#endif

namespace app {

const GameInfo kGame{.settings = "settings.toml"};
std::filesystem::path DataDir() { return "."; }
std::filesystem::path ExeDir() { return "."; }

}  // namespace app

// The Speakers row of the launcher after a start: its choices, the label that it shows and what the game plays.
static void PrintSpeakers() {
    const app::SettingDef& row = *app::Registry().Find("audio_output");
    for (const app::SettingChoice& choice : row.choices) std::cout << choice.value << ' ' << choice.label << '\n';
    std::cout << "shows " << app::ValueLabel(row, row.get()) << ", plays " << g_output << '\n';
}

int main(int argc, char** argv) {
    if (std::string_view(argv[1]) == "speakers") {
        app::Load();
        PrintSpeakers();
        return 0;
    }
    app::Registry().settings.clear();
    std::vector<std::string> values(argc - 2);
    for (size_t i = 0; i < values.size(); ++i) {
        auto& value = values[i];
        app::Registry().settings.push_back({
            .key = argv[i + 2],
            .kind = app::SettingKind::Text,
            .get = [&value] { return value; },
            .set = [&value](const std::string& s) { value = s; return true; },
        });
    }
    if (std::string_view(argv[1]) == "save") {
        for (auto& value : values) std::getline(std::cin, value);
        app::Save();
        return 0;
    }
    app::Load();
    for (const auto& value : values) std::cout << value << '\n';
}
