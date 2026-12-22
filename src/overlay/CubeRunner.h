// Kanai's Cube executor ("Upgrade Rare Item"): with the cube and its recipe page 3 open it repeats
//   right-click a rare in the backpack (it moves into the cube) -> Fill -> Transmute -> page forward -> page back
// (the page flip clears the result the dialog keeps showing), and then checks whether the rare is gone. A rare that is
// back in the backpack was refused by the game: it is remembered and never tried again. Sends real mouse input to the game.
//
// Stops at once on: Esc, the user moving the mouse, the game losing focus, the cube / recipe dialog / inventory
// closing, the recipe page not being the one the user taught us, the materials running out, the run limit, a page
// flip that does not come back, or three refused items in a row (a sign that something is wrong, not the items).
#pragma once

#include "Win32.h"

#include <string>
#include <unordered_set>

#include "CubeCraft.h"
#include "Snapshot.h"

namespace d3hud {

class CubeRunner {
public:
    // `overlay` is the HUD window (client px = overlay px), `game` the D3 window.
    void Start(HWND overlay, HWND game);
    void Stop(const char* why);
    bool Active() const { return step_ != Step::Idle; }
    void Tick(const WorldSnapshot& snap, const CubeRules& rules);
    const std::string& status() const { return status_; }
    // Items the game gave back after a transmute; the HUD marks them and the runner skips them from then on.
    const std::unordered_set<uint64_t>& rejected() const { return rejected_; }
    int done() const { return done_; }

private:
    enum class Step { Idle, Pick, Fill, Transmute, FlipNext, WaitNext, FlipPrev, WaitPrev, Judge };
    // Moves the cursor now, clicks (left or right) on a later tick - the game wants a hover first; the next action
    // waits `postMs` after the click.
    void QueueClick(const UiRect& uiRect, float screenW, float screenH, bool right, ULONGLONG hoverMs, ULONGLONG postMs);
    bool CursorMovedByUser() const;
    void Finish(const char* note);

    Step step_ = Step::Idle;
    HWND overlay_ = nullptr, game_ = nullptr;
    ULONGLONG nextAt_ = 0, startedAt_ = 0, stepSince_ = 0, transmutedAt_ = 0;
    bool clickPending_ = false, clickRight_ = false;
    ULONGLONG clickAt_ = 0, postClickMs_ = 100;
    POINT cursor_ = {-1, -1};  // where we last put the cursor (screen px)
    uint64_t itemId_ = 0;      // the rare in the cube right now
    int flipTries_ = 0;
    int attempts_ = 0;         // transmutes tried this run (the run limit counts these)
    int refusedInARow_ = 0;
    int done_ = 0;
    std::unordered_set<uint64_t> rejected_;
    std::string status_ = "idle";
};

}  // namespace d3hud
