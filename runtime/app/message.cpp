#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>

#include "core/host.h"
#endif

#include "app/app.h"
#include "app/message.h"
#include "core/diag.h"
#include "core/log.h"

namespace app {

#ifdef _WIN32

namespace {

std::wstring Wide(const std::string& text) {
    int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring wide(size_t(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(), length);
    return wide;
}

}  // namespace

std::string Utf8FromWide(const std::wstring& wide) {
    int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string text(size_t(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), text.data(), length, nullptr, nullptr);
    return text;
}

void ShowError(const char* log_area, const std::string& utf8) {
    LOGE("%s: %s", log_area, utf8.c_str());
    if (diag::UnattendedStart() || GivenDisc()) return;
    MessageBoxW(nullptr, Wide(utf8).c_str(), kGame.short_title, MB_ICONERROR | MB_TOPMOST);
}

bool Ask(const std::string& utf8_question, Unattended unattended, void* owner_window) {
    bool yes_is_default = unattended == Unattended::AnswersYes;
    if (GivenDisc() || (yes_is_default && diag::UnattendedStart())) return yes_is_default;
    UINT style = MB_YESNO | (yes_is_default ? MB_ICONQUESTION : MB_ICONWARNING | MB_DEFBUTTON2);
    return MessageBoxW(static_cast<HWND>(owner_window), Wide(utf8_question).c_str(), kGame.short_title, style) == IDYES;
}

#else

std::string Utf8FromWide(const std::wstring& wide) { return host::Utf8(wide); }

void ShowError(const char* log_area, const std::string& utf8) {
    LOGE("%s: %s", log_area, utf8.c_str());
    if (diag::UnattendedStart() || GivenDisc()) return;
    // SDL shows a message box without a parent window only from the main thread (https://wiki.libsdl.org/SDL3/SDL_ShowSimpleMessageBox).
    SDL_RunOnMainThread(
        [](void* p) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, host::Utf8(kGame.short_title).c_str(),
                                     static_cast<const std::string*>(p)->c_str(), nullptr);
        },
        const_cast<std::string*>(&utf8), true);
}

bool Ask(const std::string& utf8_question, Unattended unattended, void* owner_window) {
    bool yes_is_default = unattended == Unattended::AnswersYes;
    if (GivenDisc() || (yes_is_default && diag::UnattendedStart())) return yes_is_default;
    constexpr SDL_MessageBoxButtonFlags kReturn = SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
    constexpr SDL_MessageBoxButtonFlags kEscape = SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
    const SDL_MessageBoxButtonData buttons[] = {{yes_is_default ? kEscape : kEscape | kReturn, 0, "No"}, {yes_is_default ? kReturn : 0, 1, "Yes"}};
    std::string title = host::Utf8(kGame.short_title);
    const SDL_MessageBoxData box{yes_is_default ? SDL_MESSAGEBOX_INFORMATION : SDL_MESSAGEBOX_WARNING,
                                 static_cast<SDL_Window*>(owner_window), title.c_str(), utf8_question.c_str(), 2, buttons, nullptr};
    int picked = 0;
    return SDL_ShowMessageBox(&box, &picked) && picked == 1;
}

#endif

}  // namespace app
