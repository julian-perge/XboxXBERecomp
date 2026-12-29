#pragma once
// The host window for the rest of the runtime, without Win32 or SDL types in the signatures. Off Windows main_sdl.cpp
// implements these over the SDL window, and any thread may call them.
#include <cstdint>

namespace app::platform {

struct Size {
    uint32_t width, height;
};
// The window's drawable size in pixels. It is 0 by 0 before the window exists.
Size ClientSize();
// The size of the window's display, or of the primary display before the window exists.
Size DesktopSize();

bool HasFocus();

}  // namespace app::platform
