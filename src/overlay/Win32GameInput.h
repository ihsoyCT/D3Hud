// The real mouse, keyboard and windows behind GameInput. Kept apart from GameInput.h, so that the tests, which link the
// runners, contain no code that could move the mouse or click.
#pragma once

#include "Win32.h"

#include "GameInput.h"

namespace d3hud {

class Win32GameInput final : public GameInput {
public:
    // `overlay` is the HUD window (its client area lies over the game's), `game` the D3 window or null.
    void SetWindows(HWND overlay, HWND game) {
        overlay_ = overlay;
        game_ = game;
    }

    [[nodiscard]] uint64_t NowMs() const override;
    [[nodiscard]] bool GameExists() const override;
    [[nodiscard]] bool GameHasFocus() const override;
    void FocusGame() override;
    [[nodiscard]] bool EscPressed() const override;
    [[nodiscard]] bool Cursor(DesktopPoint* out) const override;
    void MoveCursor(DesktopPoint p) override;
    void Click(bool right) override;
    void ViewSize(float* w, float* h) const override;
    [[nodiscard]] DesktopPoint ToDesktop(float x, float y) const override;

private:
    HWND overlay_ = nullptr, game_ = nullptr;
};

}  // namespace d3hud
