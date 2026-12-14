#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "bridge/bridge.h"

namespace {

unsigned long long g_added = 0;

long Pid() {
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

std::string Status() { return "{\"host\":\"bridge test\",\"pid\":" + std::to_string(Pid()) + "}"; }

void Add(const std::string& text) {
    bridge::AddLogLine(text.data(), text.size());
    g_added++;
}

std::string FromHex(const std::string& hex) {
    std::string bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) bytes += char(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
    return bytes;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    if (std::strcmp(argv[2], "on") == 0 && !bridge::Start(bridge::Config{argv[1], Status})) return 1;
    std::printf("ready\n");
    std::fflush(stdout);
    std::string command;
    while (std::getline(std::cin, command)) {
        if (command.compare(0, 4, "add ") == 0) {
            for (unsigned long n = std::strtoul(command.c_str() + 4, nullptr, 10); n; n--)
                Add("line " + std::to_string(g_added + 1));
        } else if (command.compare(0, 5, "text ") == 0) {
            Add(FromHex(command.substr(5)));
        } else if (command == "stop") {
            bridge::Stop();
        } else if (command == "quit") {
            return 0;
        }
        std::printf("ok\n");
        std::fflush(stdout);
    }
    return 0;
}
