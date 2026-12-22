// Finds the Armory loadouts (see core/Armory.h) in the game's memory and reads which items they hold. The tables
// are found by shape - entries 0x30 apart that are the AnnIds of items we own - and their addresses are kept; every
// read checks the shape again, so a moved or freed table is noticed and searched for again. The game keeps more
// than one copy of the loadouts; all are read and their items merged.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "Armory.h"
#include "Process.h"
#include "SharedScan.h"

namespace d3hud {

class ArmoryScan : public ChunkMatcher {
public:
    explicit ArmoryScan(const std::unordered_set<uint32_t>& known) : known_(known) {
        for (uint32_t v : known_) bloom_[Slot(v)] = true;
    }
    size_t tail() const override { return (kArmoryEntries + 1) * kArmoryEntryStride; }  // one more: the entry after the table
    bool enabled() const override { return known_.size() >= kArmoryNeedKnown; }
    void Match(const uint8_t* data, size_t n, uint64_t addr, size_t chunkSize) override {
        const size_t limit = std::min(n, chunkSize);
        for (size_t o = 0; o + 4 <= limit; o += 8) {
            uint32_t v;
            memcpy(&v, data + o, 4);
            if (!bloom_[Slot(v)] || !known_.count(v)) continue;
            uint32_t entries[kArmoryEntries];
            size_t got = 0;
            for (; got < kArmoryEntries && o + got * kArmoryEntryStride + 4 <= n; ++got)
                memcpy(&entries[got], data + o + got * kArmoryEntryStride, 4);
            if (!LooksLikeArmoryTable(entries, got, known_)) continue;
            uint32_t before = kNoNeighbour, after = kNoNeighbour;
            if (o >= kArmoryEntryStride) memcpy(&before, data + o - kArmoryEntryStride, 4);
            if (o + kArmoryEntries * kArmoryEntryStride + 4 <= n) memcpy(&after, data + o + kArmoryEntries * kArmoryEntryStride, 4);
            if (ArmoryTableIsDelimited(before, after, known_)) hits_.push_back(addr + o);
        }
    }
    std::vector<uint64_t> Starts() const {
        std::vector<uint64_t> sorted = hits_;
        std::sort(sorted.begin(), sorted.end());
        return MergeArmoryStarts(sorted);
    }

private:
    static size_t Slot(uint32_t v) { return (v ^ (v >> 16)) & 0xFFFF; }  // cheap reject for the common non-id dword
    const std::unordered_set<uint32_t>& known_;
    std::vector<bool> bloom_ = std::vector<bool>(0x10000, false);
    std::vector<uint64_t> hits_;
};

class ArmoryTable {
public:
    // One pass over private memory (several seconds: run it off the publish loop). Returns the tables found.
    int Discover(const Process& proc, const std::unordered_set<uint32_t>& known) {
        ArmoryScan scan(known);
        SharedSweep(proc, {&scan});
        std::lock_guard lock(mu_);
        starts_ = scan.Starts();
        bogus_ = starts_.size() > kArmoryMaxTables;  // not loadouts (see kArmoryMaxTables): Read ignores them
        const int n = static_cast<int>(starts_.size());
        return bogus_ ? -n : n;  // negative: how many the shape wrongly matched, for the log
    }

    // The AnnIds of every item in any loadout. False when no known address holds a table (never found, or moved).
    [[nodiscard]] bool Read(const Process& proc, const std::unordered_set<uint32_t>& known,
                            std::unordered_set<uint32_t>* ids) const {
        std::vector<uint64_t> starts;
        {
            std::lock_guard lock(mu_);
            if (!bogus_) starts = starts_;
        }
        // A table starts at its first matching entry (an empty slot before it is not an id, so nothing is missed);
        // reading backwards would run into the neighbouring structure (a gem list sits in front of the first loadout).
        std::vector<uint8_t> buf(kArmoryEntries * kArmoryEntryStride);
        bool any = false;
        for (uint64_t s : starts) {
            if (!proc.Read(s, buf.data(), buf.size())) continue;
            uint32_t entries[kArmoryEntries];
            for (size_t k = 0; k < kArmoryEntries; ++k) memcpy(&entries[k], buf.data() + k * kArmoryEntryStride, 4);
            if (!LooksLikeArmoryTable(entries, kArmoryEntries, known)) continue;  // moved or freed
            any = true;
            for (uint32_t id : entries)
                if (id != 0 && id != 0xFFFFFFFFu) ids->insert(id);
        }
        return any;
    }

    // The last pass matched too many runs to be loadouts (see kArmoryMaxTables): searching again soon would find the same.
    bool bogus() const {
        std::lock_guard lock(mu_);
        return bogus_;
    }

    std::vector<uint64_t> Starts() const {  // research (--armory-scan)
        std::lock_guard lock(mu_);
        return starts_;
    }

private:
    mutable std::mutex mu_;
    std::vector<uint64_t> starts_;
    bool bogus_ = false;
};

}  // namespace d3hud
