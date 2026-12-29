#include "app/quit_prompt.h"

#include <algorithm>
#include <cfloat>
#include <chrono>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include <imgui.h>

#include "app/app.h"
#include "core/log.h"

namespace app {

namespace {

// what the window's close button does
void CloseGame() {
    LOGR("quit prompt: Quit chosen");
#ifdef _WIN32
    PostMessageW(static_cast<HWND>(Window()), WM_CLOSE, 0, 0);
#else
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
#endif
}

void DrawCentered(ImDrawList& list, float size, ImVec2 middle, ImU32 color, const char* text) {
    ImFont* font = ImGui::GetFont();
    ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    list.AddText(font, size, {middle.x - extent.x / 2, middle.y - extent.y / 2}, color, text);
}

void Draw(QuitPrompt::Choice selected) {
    constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255), kDark = IM_COL32(16, 18, 24, 255);
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float unit = std::min(screen.x / 1280.0f, screen.y / 720.0f);
    const ImVec2 middle{screen.x / 2, screen.y / 2};
    ImDrawList& list = *ImGui::GetForegroundDrawList();
    list.AddRectFilled({0, 0}, screen, IM_COL32(0, 0, 0, 140));
    list.AddRectFilled({middle.x - 340 * unit, middle.y - 130 * unit}, {middle.x + 340 * unit, middle.y + 130 * unit},
                       kDark, 12 * unit);
    DrawCentered(list, 39 * unit, {middle.x, middle.y - 80 * unit}, kWhite, "Quit the game?");
    DrawCentered(list, 26 * unit, {middle.x, middle.y - 25 * unit}, kWhite, "What you did not save is lost.");
    auto button = [&](float x, const char* text, bool chosen) {
        const ImVec2 min{middle.x + (x - 145) * unit, middle.y + 35 * unit}, max{min.x + 290 * unit, min.y + 60 * unit};
        if (chosen) list.AddRectFilled(min, max, kWhite, 8 * unit);
        else list.AddRect(min, max, IM_COL32(130, 135, 150, 255), 8 * unit, 0, 2 * unit);
        DrawCentered(list, 26 * unit, {(min.x + max.x) / 2, (min.y + max.y) / 2}, chosen ? kDark : kWhite, text);
    };
    button(-160, "Keep Playing", selected == QuitPrompt::Choice::KeepPlaying);
    button(160, "Quit", selected == QuitPrompt::Choice::Quit);
}

}  // namespace

void DrawQuitPrompt() {
    if (!input::StartedByLauncher()) return;
    static QuitPrompt prompt;
    using namespace std::chrono;
    const uint64_t now = uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    const bool was_open = prompt.Open();
    if (prompt.Step(now, input::InFront(), input::Controllers())) CloseGame();
    if (prompt.Open() != was_open) {
        input::SetMuted(prompt.Open());
        LOGR("quit prompt: %s", prompt.Open() ? "open" : "closed");
    }
    if (prompt.Open()) Draw(prompt.Selected());
}

}  // namespace app
