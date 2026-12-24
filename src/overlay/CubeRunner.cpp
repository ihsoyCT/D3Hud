#include "CubeRunner.h"

#include <format>

namespace d3hud {

static constexpr uint64_t kHoverMs = 40;          // the game wants a hover before it accepts a click
static constexpr uint64_t kInsertPostMs = 110, kFillPostMs = 110, kTransmutePostMs = 160, kFlipPostMs = 70;
static constexpr uint64_t kPageTimeoutMs = 1500;  // a page flip must show within this
static constexpr uint64_t kJudgeAfterMs = 650;    // the inventory is read every 200 ms: look at it this long after the transmute
static constexpr int kMaxFlipTries = 4;
static constexpr int kMaxRefusedInARow = 3;

void CubeRunner::Start() {
    if (Active()) return;
    if (!input_.GameExists()) {
        status_ = "needs the game window (start the overlay with --target \"Diablo III\")";
        return;
    }
    input_.FocusGame();  // the click that started us came from the overlay's ImGui
    step_ = Step::Pick;
    nextAt_ = input_.NowMs() + 150;
    clickPending_ = false;
    cursor_.Reset();
    focus_.Start(input_.NowMs());
    itemId_ = 0;
    flipTries_ = attempts_ = refusedInARow_ = done_ = 0;
    status_ = "starting";
}

void CubeRunner::Stop(const char* why) {
    if (!Active()) return;
    step_ = Step::Idle;
    clickPending_ = false;
    status_ = std::format("stopped after {} item(s): {}", done_, why);
}

void CubeRunner::Finish(const char* note) {
    step_ = Step::Idle;
    status_ = std::format("done: {} rare(s) upgraded{}", done_, note);
}

void CubeRunner::QueueClick(const UiRect& uiRect, float screenW, float screenH, bool right, uint64_t hoverMs,
                            uint64_t postMs) {
    const UiRect r = UiToScreen(uiRect, screenW, screenH);
    const DesktopPoint p = input_.ToDesktop((r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f);
    input_.MoveCursor(p);
    cursor_.PlacedAt(p);
    clickPending_ = true;
    clickRight_ = right;
    clickAt_ = input_.NowMs() + hoverMs;
    postClickMs_ = postMs;
}

static bool HasRect(const UiRect& r) { return r.x1 - r.x0 > 2.0f && r.y1 - r.y0 > 2.0f; }

void CubeRunner::Tick(const WorldSnapshot& snap, const CubeKeep& keep) {
    if (!Active()) return;
    const CubeRules& rules = keep.rules;
    const uint64_t now = input_.NowMs();
    const UiLayout& ui = snap.ui;
    // --- abort conditions (checked every frame) ---
    if (input_.EscPressed()) return Stop("Esc");
    if (cursor_.MovedByUser(input_)) return Stop("mouse moved");
    const Focus focus = focus_.Check(input_);
    if (focus == Focus::Lost) return Stop("game lost focus");
    if (focus == Focus::Refused) return Stop("the game did not get the focus");
    if (!ui.cubeOpen || !ui.cubeRecipesOpen || !ui.inventoryOpen) return Stop("the cube or the inventory was closed");
    if (focus == Focus::Waiting) return;

    float w = 0.f, h = 0.f;
    input_.ViewSize(&w, &h);
    const uint64_t extra = static_cast<uint64_t>(rules.extraDelayMs);

    if (clickPending_) {
        if (now < clickAt_) return;
        input_.Click(clickRight_);
        clickPending_ = false;
        nextAt_ = now + postClickMs_ + extra;  // let the game see the click
        return;
    }
    if (now < nextAt_) return;

    auto present = [&](uint64_t id) {
        for (uint16_t k = 0; k < snap.itemCount; ++k)
            if (snap.items[k].id == id && snap.items[k].location == kItemLocationBackpack) return true;
        return false;
    };

    switch (step_) {
        case Step::Pick: {
            if (!CubePageIs(ui, rules.upgradeSig)) return Stop("the cube is not on the Upgrade Rare page you taught me");
            const bool limitReached = rules.maxPerRun > 0 && attempts_ >= rules.maxPerRun;
            if (limitReached) return Finish(" (run limit reached)");
            if (UpgradeRareAffordable(snap.wallet) <= 0) return Finish(" (out of materials)");
            // next candidate: column by column, top to bottom (the order the game lays items out)
            const ItemSnapshot* best = nullptr;
            for (uint16_t i = 0; i < snap.itemCount; ++i) {
                const ItemSnapshot& it = snap.items[i];
                if (!IsUpgradeRareCandidate(it, keep, rejected_)) continue;
                if (best == nullptr || it.gridX < best->gridX || (it.gridX == best->gridX && it.gridY < best->gridY)) best = &it;
            }
            if (best == nullptr) return Finish("");
            UiRect r;
            if (!ItemScreenRect(ui, best->location, best->gridX, best->gridY, best->height, &r))
                return Stop("item position unknown");
            itemId_ = best->id;
            QueueClick(r, w, h, true, kHoverMs, kInsertPostMs);
            status_ = std::format("upgrading {} ({} done)", best->name, done_);
            step_ = Step::Fill;
            break;
        }
        case Step::Fill:
            if (!HasRect(ui.cubeFillButton)) return Stop("Fill button not found");
            QueueClick(ui.cubeFillButton, w, h, false, kHoverMs, kFillPostMs);
            step_ = Step::Transmute;
            break;
        case Step::Transmute:
            if (!HasRect(ui.cubeTransmuteButton)) return Stop("Transmute button not found");
            QueueClick(ui.cubeTransmuteButton, w, h, false, kHoverMs, kTransmutePostMs);
            transmutedAt_ = now;
            ++attempts_;
            step_ = Step::FlipNext;
            break;
        case Step::FlipNext:
            if (!HasRect(ui.cubePageNext)) return Stop("page arrow not found");
            QueueClick(ui.cubePageNext, w, h, false, kHoverMs, kFlipPostMs);
            stepSince_ = now;
            step_ = Step::WaitNext;
            break;
        case Step::WaitNext:
            if (!CubePageIs(ui, rules.upgradeSig)) {  // the page changed
                flipTries_ = 0;
                step_ = Step::FlipPrev;
            } else if (now - stepSince_ > kPageTimeoutMs + extra) {
                Stop("the page did not turn");
            }
            break;
        case Step::FlipPrev:
            if (!HasRect(ui.cubePagePrev)) return Stop("page arrow not found");
            QueueClick(ui.cubePagePrev, w, h, false, kHoverMs, kFlipPostMs);
            stepSince_ = now;
            step_ = Step::WaitPrev;
            break;
        case Step::WaitPrev:
            if (CubePageIs(ui, rules.upgradeSig)) {
                step_ = Step::Judge;
            } else if (now - stepSince_ > kPageTimeoutMs + extra) {
                if (++flipTries_ >= kMaxFlipTries) return Stop("could not get back to the Upgrade Rare page");
                step_ = Step::FlipPrev;
            }
            break;
        case Step::Judge: {
            if (now < transmutedAt_ + kJudgeAfterMs + extra) return;
            if (present(itemId_)) {
                // the game gave it back: refused (a rare below the level limit). Never again.
                rejected_.insert(itemId_);
                if (++refusedInARow_ >= kMaxRefusedInARow)
                    return Stop("the game refused 3 items in a row (materials? wrong page?)");
            } else {
                ++done_;
                refusedInARow_ = 0;
            }
            step_ = Step::Pick;
            break;
        }
        case Step::Idle:
            break;
    }
}

}  // namespace d3hud
