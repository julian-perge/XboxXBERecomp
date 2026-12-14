#pragma once
#include <cstdint>

union SDL_Event;

namespace input {

// the console controller's report, analog buttons are 0-255
struct Pad {
    bool connected = false;
    uint16_t buttons = 0;  // dpad up/down/left/right, start, back, left thumb, right thumb
    uint8_t analog[8] = {};  // A B X Y black white left trigger right trigger
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

void Init();  // window thread, before boot; the game code window starts it earlier
// window thread, each event of its loop: SDL's events are pumped there alone, so the plug and unplug notices come from it
void OnEvent(const SDL_Event& e);
#ifndef _WIN32
// window thread, each turn of its loop: the next state of the XBE_VIRTUAL_PAD test controller
void Tick();
#endif
uint16_t HeldOnAnyController();  // face buttons as XINPUT_GAMEPAD_A/B/X/Y masks, GameInfo::pad left out
// the controller on that port, then GameInfo::pad
Pad Poll(int port);
void SetBridgePad(const Pad& pad);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace input
