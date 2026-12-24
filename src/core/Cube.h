// Kanai's Cube: the four powers that are active right now, and the list of items whose power has been extracted.
// Both live in the character's data block in the game's heap (measured live, see analysis/ENGINE_MINING.md):
//  - the extracted list: 512 dwords of item GBIDs (0xFFFFFFFF = empty), filled from slot 0 in the order of extraction,
//    followed by one dword with the number of items;
//  - the active powers: four GBIDs, 33124 bytes BEFORE that list (weapon, armor, jewelry, universal; 0xFFFFFFFF = empty).
// Pure logic, no game access.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace d3hud {

constexpr int kCubeSlots = 4;
constexpr size_t kCubeListEntries = 512;
constexpr size_t kCubeListDwords = kCubeListEntries + 1;  // the entries and the count
constexpr uint64_t kCubeSlotsBefore = 33124;              // the active slots start this many bytes before the list (TurboHUD: 33120)
constexpr uint32_t kCubeEmpty = 0xFFFFFFFFu;
constexpr int kCubeNameLen = 48;

// In the snapshot (trivially copyable). valid = 0: the reader has not found the cube data (yet).
struct CubeSnapshot {
    uint32_t valid = 0;
    uint32_t gbid[kCubeSlots] = {kCubeEmpty, kCubeEmpty, kCubeEmpty, kCubeEmpty};
    char name[kCubeSlots][kCubeNameLen] = {};  // the English item name, empty for an empty slot or an unknown item
};

// words[0..511] = the entries, words[512] = the count. True when this is the extracted list: it starts with a legendary
// item we know, (nearly) every filled entry is one, and the count after it is their number. One entry in ten may be
// unknown: a legendary our item table has not (a newer game version) must not hide the whole list. More than that is an
// item database or a loot cache. An empty list (nothing extracted yet) cannot be told from any other run of 0xFFFFFFFF
// and is not recognised.
inline bool LooksLikeCubeList(const uint32_t* words, const std::unordered_set<uint32_t>& legendaryGbids) {
    const uint32_t count = words[kCubeListEntries];
    if (count == 0 || count > kCubeListEntries) return false;  // first: rejects almost every other place at once
    if (words[0] == kCubeEmpty || legendaryGbids.count(words[0]) == 0) return false;
    size_t filled = 0, unknown = 0;
    for (size_t i = 0; i < kCubeListEntries; ++i) {
        if (words[i] == kCubeEmpty) continue;
        ++filled;
        if (legendaryGbids.count(words[i]) == 0) ++unknown;
    }
    return filled == count && unknown * 10 <= filled;
}

}  // namespace d3hud
