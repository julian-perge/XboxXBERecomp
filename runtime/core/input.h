#pragma once
#include <cstdint>

namespace input {

// the console controller's report, analog buttons are 0-255
struct Pad {
    bool connected = false;
    uint16_t buttons = 0;  // dpad up/down/left/right, start, back, left thumb, right thumb
    uint8_t analog[8] = {};  // A B X Y black white left trigger right trigger
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

void Init();  // window thread, before boot
#if !defined(_WIN32)
// Window thread, for each SDL event of its loop. On macOS it opens a controller that was plugged in and closes one that
// was removed; on the other hosts it does nothing.
void OnEvent(const void* sdl_event);
// Window thread, once per turn of its loop: applies the next state of the XBE_VIRTUAL_PAD test controller.
void Tick();
#endif
// the controller on that port, then GameInfo::pad
Pad Poll(int port);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace input
