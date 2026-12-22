#include "SalvageRunner.h"

#include <algorithm>
#include <format>

namespace d3hud {

static constexpr uint64_t kItemTimeoutMs = 3000;  // a clicked item must vanish within this
static constexpr uint64_t kBatchTimeoutMs = 6000;  // "salvage all" must finish within this
static constexpr uint64_t kQuestionTimeoutMs = 3000;  // a confirmation must close within this
static constexpr uint64_t kBurstHoverMs = 30, kBurstPostMs = 40;    // ordinary items, burst mode
static constexpr uint64_t kCarefulHoverMs = 60, kCarefulPostMs = 150;  // legendaries / burst off
static constexpr uint64_t kConfirmHoverMs = 30, kConfirmPostMs = 70, kConfirmRetryMs = 150;  // the prompt's OK
static constexpr uint64_t kPromptWaitMs = 900;  // a legendary click that raises no prompt
static constexpr size_t kMaxInFlight = 4;

void SalvageRunner::Start() {
    if (Active()) return;
    if (!input_.GameExists()) {
        status_ = "needs the game window (start the overlay with --target \"Diablo III\")";
        return;
    }
    input_.FocusGame();  // the click that started us came from the overlay's ImGui
    step_ = Step::Batch;
    nextAt_ = input_.NowMs() + 150;
    questionSince_ = 0;
    clickPending_ = false;
    cursor_.Reset();
    focus_.Start(input_.NowMs());
    flights_.clear();
    batchIdx_ = 0;
    done_ = 0;
    status_ = "starting";
}

void SalvageRunner::Stop(const char* why) {
    if (!Active()) return;
    step_ = Step::Idle;
    clickPending_ = false;
    flights_.clear();
    status_ = std::format("stopped after {} item(s): {}", done_, why);
}

void SalvageRunner::Finish(const char* note) {
    step_ = Step::Idle;
    flights_.clear();
    status_ = std::format("done: {} item(s) salvaged{}", done_, note);
}

void SalvageRunner::QueueClick(const UiRect& uiRect, float screenW, float screenH, uint64_t hoverMs,
                               uint64_t postMs) {
    const UiRect r = UiToScreen(uiRect, screenW, screenH);
    const DesktopPoint p = input_.ToDesktop((r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f);
    input_.MoveCursor(p);
    cursor_.PlacedAt(p);
    clickPending_ = true;
    clickAt_ = input_.NowMs() + hoverMs;
    postClickMs_ = postMs;
}

void SalvageRunner::Tick(const WorldSnapshot& snap, const SafeArea& safe, const SalvageRules& rules) {
    if (!Active()) return;
    const uint64_t now = input_.NowMs();
    // --- abort conditions (checked every frame) ---
    if (input_.EscPressed()) return Stop("Esc");
    if (cursor_.MovedByUser(input_)) return Stop("mouse moved");
    const Focus focus = focus_.Check(input_);
    if (focus == Focus::Lost) return Stop("game lost focus");
    if (focus == Focus::Refused) return Stop("the game did not get the focus");
    if (!snap.ui.salvageOpen || !snap.ui.inventoryOpen) return Stop("salvage tab / inventory closed");
    if (focus == Focus::Waiting) return;

    float w = 0.f, h = 0.f;
    input_.ViewSize(&w, &h);

    if (clickPending_) {
        if (now < clickAt_) return;
        input_.Click(false);
        clickPending_ = false;
        nextAt_ = now + postClickMs_ + static_cast<uint64_t>(rules.extraDelayMs);  // let the game see the click
        return;
    }
    if (now < nextAt_) return;

    // The legendary "are you sure?" prompt can appear after any item click. Only a question that a click of ours can have
    // raised is answered: one that was open before asks about something the user did.
    if (snap.ui.confirmOpen) {
        if (questionSince_ == 0) questionSince_ = now;
        if (now - questionSince_ > kQuestionTimeoutMs) return Stop("a question of the game stays open");
        const bool ours = !flights_.empty() || step_ == Step::WaitBatch;
        if (ours && now - confirmAt_ > kConfirmRetryMs) {
            QueueClick(snap.ui.confirmOk, w, h, kConfirmHoverMs, kConfirmPostMs);
            confirmAt_ = now;
            promptHandled_ = true;
        }
        return;
    }
    questionSince_ = 0;

    // clicked items that are gone from the backpack are done; one that stays is an error
    for (size_t i = 0; i < flights_.size();) {
        bool present = false;
        for (uint16_t k = 0; k < snap.itemCount && !present; ++k)
            present = snap.items[k].id == flights_[i].id && snap.items[k].location == kItemLocationBackpack;
        if (!present) {
            ++done_;
            flights_.erase(flights_.begin() + static_cast<std::ptrdiff_t>(i));
        } else if (now - flights_[i].at > kItemTimeoutMs) {
            return Stop("an item did not salvage (salvage cursor lost?)");
        } else {
            ++i;
        }
    }

    // next backpack candidate that is not already in flight: column by column, top to bottom
    // (the order the game lays items out)
    auto nextCandidate = [&]() -> const ItemSnapshot* {
        const ItemSnapshot* best = nullptr;
        for (uint16_t i = 0; i < snap.itemCount; ++i) {
            const ItemSnapshot& it = snap.items[i];
            if (!IsSalvageCandidate(it, safe, rules, snap.items, snap.itemCount)) continue;
            bool inFlight = false;
            for (const Flight& f : flights_) inFlight |= f.id == it.id;
            if (inFlight) continue;
            if (best == nullptr || it.gridX < best->gridX || (it.gridX == best->gridX && it.gridY < best->gridY)) best = &it;
        }
        return best;
    };

    const auto limitReached = [&] {
        return rules.maxPerRun > 0 && done_ + static_cast<int>(flights_.size()) >= rules.maxPerRun;
    };

    switch (step_) {
        case Step::Batch: {
            // the game's own "salvage all blue / yellow" buttons, where safe: one click clears a quality
            while (batchIdx_ < 2) {
                const ItemRarity quality = batchIdx_ == 0 ? ItemRarity::Magic : ItemRarity::Rare;
                const UiRect& button = batchIdx_ == 0 ? snap.ui.salvageMagicButton : snap.ui.salvageRareButton;
                ++batchIdx_;
                if (!rules.useGameSalvageAll || button.x1 <= button.x0) continue;
                if (!CanSalvageAllOfQuality(quality, snap.items, snap.itemCount, safe, rules)) continue;
                batchQuality_ = quality;
                batchCount_ = 0;
                for (uint16_t i = 0; i < snap.itemCount; ++i)
                    batchCount_ += snap.items[i].location == kItemLocationBackpack && snap.items[i].rarity == quality;
                // the button takes them all: when the run limit does not allow that, they are clicked one by one
                if (rules.maxPerRun > 0 && done_ + batchCount_ > rules.maxPerRun) continue;
                QueueClick(button, w, h, kCarefulHoverMs, 200);
                batchSince_ = now;
                status_ = quality == ItemRarity::Magic ? "salvage all blue" : "salvage all yellow";
                step_ = Step::WaitBatch;
                return;
            }
            step_ = Step::Anvil;
            break;
        }
        case Step::WaitBatch: {
            bool any = false;
            for (uint16_t i = 0; i < snap.itemCount && !any; ++i)
                any = snap.items[i].location == kItemLocationBackpack && snap.items[i].rarity == batchQuality_;
            if (!any) {
                done_ += batchCount_;
                nextAt_ = now + 120;
                step_ = Step::Batch;  // the other quality, then the anvil
            } else if (now - batchSince_ > kBatchTimeoutMs) {
                Stop("the game's salvage-all button did not finish");
            }
            break;
        }
        case Step::Anvil:
            if (nextCandidate() == nullptr) return Finish("");  // nothing left for the item-by-item pass
            if (limitReached()) return Finish(" (run limit reached)");
            if (snap.ui.salvageButton.x1 <= snap.ui.salvageButton.x0) return Stop("anvil button not found");
            QueueClick(snap.ui.salvageButton, w, h, kCarefulHoverMs, 250);
            status_ = "anvil";
            step_ = Step::NextItem;
            break;
        case Step::NextItem: {
            const ItemSnapshot* best = nextCandidate();
            if (best == nullptr || limitReached()) {
                if (!flights_.empty()) return;  // wait for the last clicks to land
                return Finish(best != nullptr ? " (run limit reached)" : "");
            }
            // fast mode: everything is pipelined, a legendary/set only waits for its own prompt;
            // otherwise one item at a time
            const bool careful = !rules.burst;
            const bool needsPrompt = best->rarity == ItemRarity::Legendary || best->rarity == ItemRarity::Set;
            if ((careful && !flights_.empty()) || flights_.size() >= kMaxInFlight) return;
            UiRect r;
            if (!ItemScreenRect(snap.ui, best->location, best->gridX, best->gridY, best->height, &r))
                return Stop("item position unknown");
            QueueClick(r, w, h, careful ? kCarefulHoverMs : kBurstHoverMs, careful ? kCarefulPostMs : kBurstPostMs);
            flights_.push_back({best->id, now});
            status_ = std::format("salvaging {} ({} done)", best->name, done_);
            if (careful) {
                step_ = Step::WaitGone;
            } else if (needsPrompt) {
                step_ = Step::WaitPrompt;
                promptItem_ = best->id;
                promptSince_ = now;
                promptHandled_ = false;
            }
            break;
        }
        case Step::WaitPrompt: {
            // the prompt shows up shortly after the click; once its OK has been clicked (or the item is
            // already gone, or no prompt came) carry on - the item's disappearance is verified later
            bool stillThere = false;
            for (const Flight& f : flights_) stillThere |= f.id == promptItem_;
            if (promptHandled_ || !stillThere || now - promptSince_ > kPromptWaitMs) {
                nextAt_ = std::max(nextAt_, now + 20);
                step_ = Step::NextItem;
            }
            break;
        }
        case Step::WaitGone:
            if (flights_.empty()) {
                nextAt_ = now + 60 + static_cast<uint64_t>(rules.extraDelayMs);
                step_ = Step::NextItem;
            }
            break;
        case Step::Idle:
            break;
    }
}

}  // namespace d3hud
