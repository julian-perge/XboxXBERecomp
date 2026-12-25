#include <iostream>

#include "app/app.h"
#include "app/platform.h"
#include "app/setting_list.h"
#include "audio/audio.h"
#include "core/log.h"
#include "gpu/backend.h"

void logx::Write(Level, const char*, ...) {}
void audio::SetOutputMode(uint32_t) {}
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

SettingList& Registry() {
    static SettingList list;
    return list;
}

}  // namespace app

int main(int argc, char** argv) {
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
