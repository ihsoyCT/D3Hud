// How often the reader re-reads the inventory. It is a large read (every item, megabytes of records), so once a second
// has to do while playing; at the blacksmith's anvil and at Kanai's Cube the runners wait for clicked items to vanish, and
// there it is five times a second. Pure logic.
#pragma once

#include <cstdint>

#include "Snapshot.h"

namespace d3hud {

class InventoryPace {
public:
    static constexpr uint64_t kSlowMs = 1000, kFastMs = 200;

    // What the game shows, once it has been read for a snapshot. Remembered here, because the snapshot that is being
    // built when the next refresh is decided does not know it yet.
    void Seen(const UiLayout& ui) { fast_ = ui.salvageOpen != 0 || ui.cubeOpen != 0; }
    [[nodiscard]] bool Due(uint64_t nowMs) const { return !read_ || nowMs - readAt_ >= (fast_ ? kFastMs : kSlowMs); }
    void Read(uint64_t nowMs) {
        readAt_ = nowMs;
        read_ = true;
    }

private:
    uint64_t readAt_ = 0;
    bool read_ = false, fast_ = false;
};

}  // namespace d3hud
