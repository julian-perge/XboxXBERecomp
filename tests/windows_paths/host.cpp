#include <windows.h>

#include <cstdio>
#include <filesystem>

int main() {
    std::printf("GetACP() = %u\n", GetACP());
    if (GetACP() != CP_UTF8) return 1;

    const auto path = std::filesystem::current_path() / "probe.txt";
    auto* file = std::fopen(path.string().c_str(), "rb");
    if (!file) return 2;
    return std::fclose(file);
}
