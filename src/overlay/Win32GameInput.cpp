#include "Win32GameInput.h"

namespace d3hud {

uint64_t Win32GameInput::NowMs() const { return GetTickCount64(); }

bool Win32GameInput::GameExists() const { return game_ != nullptr && IsWindow(game_); }

bool Win32GameInput::GameHasFocus() const { return GetForegroundWindow() == game_; }

void Win32GameInput::FocusGame() {
    // retry once: Windows sometimes refuses the first switch
    for (int i = 0; i < 2 && GetForegroundWindow() != game_; ++i) {
        SetForegroundWindow(game_);
        Sleep(50);
    }
}

bool Win32GameInput::EscPressed() const { return (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0; }

bool Win32GameInput::Cursor(DesktopPoint* out) const {
    POINT p;
    if (!GetCursorPos(&p)) return false;
    *out = {p.x, p.y};
    return true;
}

void Win32GameInput::MoveCursor(DesktopPoint p) { SetCursorPos(p.x, p.y); }

void Win32GameInput::Click(bool right) {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof(INPUT));
}

void Win32GameInput::ViewSize(float* w, float* h) const {
    RECT client = {};
    GetClientRect(overlay_, &client);
    *w = static_cast<float>(client.right);
    *h = static_cast<float>(client.bottom);
}

DesktopPoint Win32GameInput::ToDesktop(float x, float y) const {
    POINT p{static_cast<LONG>(x), static_cast<LONG>(y)};
    ClientToScreen(overlay_, &p);
    return {p.x, p.y};
}

}  // namespace d3hud
