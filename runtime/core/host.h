#pragma once
// What the host OS says about this process on the SDL hosts (Linux and macOS). Windows has its own calls in place.
#if !defined(_WIN32)
#include <string>
#include <vector>

namespace host {

// The absolute path of this executable with symlinks resolved, empty when the OS does not tell.
std::string ExePath();
// This process's argument vector, empty when the OS does not tell.
std::vector<std::string> CommandLine();
// Names the calling thread for debuggers and crash reports.
void NameThread(const char* name);
// UTF-8 from the wide strings of app::GameInfo, where wchar_t is one UTF-32 code unit.
std::string Utf8(const std::wstring& wide);

}  // namespace host
#endif
