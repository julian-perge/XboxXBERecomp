// The part of SDL that runtime/app/message.cpp uses, so that the test needs no SDL. host.cpp has the functions.
#pragma once
#include <cstdint>

struct SDL_Window;
struct SDL_MessageBoxColorScheme;
using SDL_MessageBoxFlags = uint32_t;
using SDL_MessageBoxButtonFlags = uint32_t;
inline constexpr SDL_MessageBoxFlags SDL_MESSAGEBOX_ERROR = 0x10, SDL_MESSAGEBOX_WARNING = 0x20, SDL_MESSAGEBOX_INFORMATION = 0x40;
inline constexpr SDL_MessageBoxButtonFlags SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT = 1, SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT = 2;

struct SDL_MessageBoxButtonData {
    SDL_MessageBoxButtonFlags flags;
    int buttonID;
    const char* text;
};
struct SDL_MessageBoxData {
    SDL_MessageBoxFlags flags;
    SDL_Window* window;
    const char* title;
    const char* message;
    int numbuttons;
    const SDL_MessageBoxButtonData* buttons;
    const SDL_MessageBoxColorScheme* colorScheme;
};

bool SDL_RunOnMainThread(void (*callback)(void*), void* userdata, bool wait_complete);
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags flags, const char* title, const char* message, SDL_Window* window);
bool SDL_ShowMessageBox(const SDL_MessageBoxData* data, int* button);
