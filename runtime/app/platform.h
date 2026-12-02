#pragma once
// The host window for the rest of the runtime, without Win32 or SDL types in the signatures. Off Windows main_sdl.cpp
// implements these over the SDL window. Any thread may call them once the window exists, except where noted.
#include <cstdint>

#ifndef _WIN32
struct SDL_Window;
#endif

namespace app::platform {

// HWND on Windows, SDL_Window* elsewhere: the pointer app::Window() returns
using NativeWindow = void*;
NativeWindow NativeHandle();

#ifndef _WIN32
SDL_Window* SdlWindow();
#endif

struct Size {
    uint32_t width, height;
};
Size ClientSize();   // the window's drawable in pixels, 0 by 0 before the window is up
Size DesktopSize();  // the window's display, the primary display before the window is up

bool HasFocus();
bool IsVisible();
bool IsMinimized();
void SetVisible(bool visible);  // window thread
void Raise();                   // window thread
void SetCursorVisible(bool visible);  // window thread
bool CursorVisible();

}  // namespace app::platform
