// The Armory (loadouts) of the active character. The game keeps each loadout as a table of 48-byte entries whose
// first dword is the item's AnnId (ACD record +0x88): head, torso, off hand, main hand, hands, waist, feet, shoulders,
// legs, bracers, ring, ring, amulet, potion (measured live, see analysis/ENGINE_MINING.md). The reader finds the
// tables by shape: a run of entries that are AnnIds of items we know. Pure logic, no game access.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace d3hud {

constexpr size_t kArmoryEntryStride = 0x30;  // bytes between two entries of a loadout
constexpr size_t kArmoryEntries = 14;        // 13 gear slots + potion
constexpr size_t kArmoryNeedKnown = 5;       // entries that must be AnnIds of known items for a table (noise has <= 3)
constexpr size_t kArmoryMaxStray = 1;        // entries that may be neither a known item nor 0xFFFFFFFF

// entries[k] = the first dword of entry k (k < n). True if enough of them are known item ids AND they sit next to
// each other: a loadout fills neighbouring slots, while a list that merely holds our gems at every second entry
// (seen live) must not count.
inline bool LooksLikeArmoryTable(const uint32_t* entries, size_t n, const std::unordered_set<uint32_t>& known,
                                 size_t need = kArmoryNeedKnown) {
    size_t hit = 0, pairs = 0, stray = 0;
    bool prev = false;
    for (size_t k = 0; k < n; ++k) {
        const bool is = entries[k] != 0 && entries[k] != 0xFFFFFFFFu && known.count(entries[k]) != 0;
        if (is) ++hit;
        if (is && prev) ++pairs;
        if (!is && entries[k] != 0xFFFFFFFFu) ++stray;  // neither one of our items nor the empty marker
        prev = is;
    }
    // A loadout holds our items and empty markers only. A dense region of ids (a list of all our items, seen live with a
    // big stash) has the odd known id between lots of other values: at most one stray entry is tolerated (an item whose
    // record we have not placed yet).
    return hit >= need && pairs >= 3 && stray <= kArmoryMaxStray;
}

// A loadout is a table of exactly kArmoryEntries entries with something else around it. A run inside a bigger array that
// lists all our items (seen live with a big stash: 247,000 "tables", and the reader re-read them every second) has known
// ids on both sides of every position. `before` / `after` = the first dword of the entry just before / after the 14,
// or kNoNeighbour when it is not readable.
constexpr uint32_t kNoNeighbour = 0xFFFFFFFEu;
inline bool ArmoryTableIsDelimited(uint32_t before, uint32_t after, const std::unordered_set<uint32_t>& known) {
    return (before == kNoNeighbour || known.count(before) == 0) && (after == kNoNeighbour || known.count(after) == 0);
}

// More tables than this cannot be loadouts (the game keeps a few copies of at most a dozen loadouts): the shape matched
// something else. Better to know nothing than to read hundreds of thousands of addresses every second.
constexpr size_t kArmoryMaxTables = 24;

// Merge the first-hit addresses of a sweep into one start per table: a table is reported once at its first
// matching entry; later hits on the same 0x30 grid within one table length are the same table.
template <typename Vec>
inline Vec MergeArmoryStarts(Vec starts) {
    Vec out;
    uint64_t lastStart = 0;
    bool have = false;
    for (const auto start : starts) {  // sorted ascending
        if (have && start - lastStart < kArmoryEntries * kArmoryEntryStride && (start - lastStart) % kArmoryEntryStride == 0)
            continue;
        out.push_back(start);
        lastStart = start;
        have = true;
    }
    return out;
}

}  // namespace d3hud
