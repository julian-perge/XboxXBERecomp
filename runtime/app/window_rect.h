#pragma once

#include <algorithm>
#include <string_view>

#include "app/app.h"

namespace app {

constexpr bool UseFullscreen(DisplayMode mode, std::string_view driver) {
    // Wayland leaves the position of ordinary windows to the compositor.
    return mode == DisplayMode::Fullscreen || (mode == DisplayMode::Borderless && driver == "wayland");
}

struct WindowRect {
    int x, y, w, h;
};

constexpr WindowRect FitWindow(WindowRect work, Mode size, int frame_w, int frame_h) {
    int w = std::max(int(size.width), 1), h = std::max(int(size.height), 1);
    int max_w = std::max(work.w - frame_w, 1), max_h = std::max(work.h - frame_h, 1);
    if (w > max_w || h > max_h) {
        if (int64_t(w) * max_h > int64_t(h) * max_w) {
            h = std::max(int(int64_t(h) * max_w / w), 1);
            w = max_w;
        } else {
            w = std::max(int(int64_t(w) * max_h / h), 1);
            h = max_h;
        }
    }
    return {work.x + (work.w - frame_w - w) / 2, work.y + (work.h - frame_h - h) / 2, w, h};
}

}
