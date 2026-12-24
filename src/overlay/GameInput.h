// What the salvage and the cube runner need from Windows: the time, the mouse, the Esc key and the focus. An interface, so
// that the tests can run both against a fake game. Win32GameInput (part of the overlay only) is the one place in the
// program that sends input; nothing but the two runners may use it (see "Safety boundaries" in AGENTS.md).
#pragma once

#include <cstdint>
#include <cstdlib>

namespace d3hud {

struct DesktopPoint {
    long x = 0, y = 0;  // negative on a monitor left of or above the main one
};

class GameInput {
public:
    virtual ~GameInput() = default;

    [[nodiscard]] virtual uint64_t NowMs() const = 0;
    [[nodiscard]] virtual bool GameExists() const = 0;  // the game's window is known and still there
    [[nodiscard]] virtual bool GameHasFocus() const = 0;
    virtual void FocusGame() = 0;                       // asks for it; Windows may refuse
    [[nodiscard]] virtual bool EscPressed() const = 0;
    [[nodiscard]] virtual bool Cursor(DesktopPoint* out) const = 0;  // false: cannot be read right now
    virtual void MoveCursor(DesktopPoint p) = 0;
    virtual void Click(bool right) = 0;                 // where the cursor is
    virtual void ViewSize(float* w, float* h) const = 0;  // the game's picture in pixels (the overlay lies exactly over it)
    [[nodiscard]] virtual DesktopPoint ToDesktop(float x, float y) const = 0;  // from a pixel of that picture
};

// Where a runner put the cursor, to notice that the user has taken the mouse. "Not moved yet" is a state of its own:
// every coordinate can be a real one, so none can stand for it.
class CursorWatch {
public:
    void Reset() { placed_ = false; }
    void PlacedAt(DesktopPoint p) {
        at_ = p;
        placed_ = true;
    }
    [[nodiscard]] bool MovedByUser(const GameInput& input) const {
        DesktopPoint p;
        if (!placed_ || !input.Cursor(&p)) return false;
        return std::labs(p.x - at_.x) > kTolerancePx || std::labs(p.y - at_.y) > kTolerancePx;
    }

private:
    static constexpr long kTolerancePx = 12;
    DesktopPoint at_;
    bool placed_ = false;
};

// Whether the game has the focus during a run. Windows may take a moment to give it to the game after the start, or
// refuse it: until it is there nothing may be clicked, because the click would go to whatever window lies in front.
enum class Focus { Ready, Waiting, Refused, Lost };

class FocusWatch {
public:
    void Start(uint64_t nowMs) {
        startedAt_ = nowMs;
        had_ = false;
    }
    [[nodiscard]] Focus Check(const GameInput& input) {
        if (input.GameHasFocus()) {
            had_ = true;
            return Focus::Ready;
        }
        if (had_) return Focus::Lost;
        return input.NowMs() - startedAt_ > kGraceMs ? Focus::Refused : Focus::Waiting;
    }

private:
    static constexpr uint64_t kGraceMs = 1500;
    uint64_t startedAt_ = 0;
    bool had_ = false;
};

}  // namespace d3hud
