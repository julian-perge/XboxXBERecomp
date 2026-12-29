#pragma once
#include <string>

namespace app {

void ShowError(const char* log_area, const std::string& utf8);

enum class Unattended { AnswersYes, WaitsForAPerson };
bool Ask(const std::string& utf8_question, Unattended unattended, void* owner_window = nullptr);

std::string Utf8FromWide(const std::wstring& wide);

}  // namespace app
