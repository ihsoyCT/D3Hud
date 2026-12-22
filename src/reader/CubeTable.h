// Finds Kanai's Cube data in the game's memory (see core/Cube.h) and reads the four active powers. The list of extracted
// items is found by shape - 512 dwords holding only legendary GBIDs, then their count - and its address is kept; the
// active powers sit at a fixed distance before it. Every read checks the shape again, so a moved or freed list is
// noticed and searched for again.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "Cube.h"
#include "Process.h"
#include "SharedScan.h"
#include "SnoTable.h"

namespace d3hud {

class CubeScan : public ChunkMatcher {
public:
    explicit CubeScan(const std::unordered_set<uint32_t>& legendary) : legendary_(legendary) {
        for (uint32_t v : legendary_) bloom_[Slot(v)] = true;
    }
    size_t tail() const override { return kCubeListDwords * 4; }
    bool enabled() const override { return !legendary_.empty(); }
    void Match(const uint8_t* data, size_t n, uint64_t addr, size_t chunkSize) override {
        const size_t limit = std::min(n, chunkSize);
        for (size_t o = 0; o + 4 <= limit; o += 8) {  // the heap block's fields are 8-aligned
            uint32_t v;
            memcpy(&v, data + o, 4);
            if (!bloom_[Slot(v)] || !legendary_.count(v) || o + kCubeListDwords * 4 > n) continue;
            uint32_t words[kCubeListDwords];
            memcpy(words, data + o, sizeof(words));
            if (LooksLikeCubeList(words, legendary_)) hits_.push_back(addr + o);
        }
    }
    const std::vector<uint64_t>& hits() const { return hits_; }

private:
    static size_t Slot(uint32_t v) { return (v ^ (v >> 16)) & 0xFFFF; }  // cheap reject for the common non-id dword
    const std::unordered_set<uint32_t>& legendary_;
    std::vector<bool> bloom_ = std::vector<bool>(0x10000, false);
    std::vector<uint64_t> hits_;
};

class CubeTable {
public:
    // One pass over private memory (several seconds: run it off the publish loop). Returns the lists found.
    int Discover(const Process& proc, const std::unordered_set<uint32_t>& legendary) {
        CubeScan scan(legendary);
        SharedSweep(proc, {&scan});
        std::lock_guard lock(mu_);
        lists_ = scan.hits();
        return static_cast<int>(lists_.size());
    }

    // The four active powers; false when no known address still holds the list (never found, or moved).
    [[nodiscard]] bool Read(const Process& proc, const std::unordered_set<uint32_t>& legendary, const ItemNameTable& names,
                            CubeSnapshot* out) const {
        std::vector<uint64_t> lists;
        {
            std::lock_guard lock(mu_);
            lists = lists_;
        }
        for (uint64_t at : lists) {
            if (at < kCubeSlotsBefore) continue;
            uint32_t words[kCubeListDwords];
            uint32_t slots[kCubeSlots];
            if (!proc.Read(at, words, sizeof(words)) || !LooksLikeCubeList(words, legendary)) continue;  // moved or freed
            if (!proc.Read(at - kCubeSlotsBefore, slots, sizeof(slots))) continue;
            CubeSnapshot c;
            c.valid = 1;
            for (int i = 0; i < kCubeSlots; ++i) {
                c.gbid[i] = slots[i];
                const ItemNameInfo* info = slots[i] == kCubeEmpty ? nullptr : names.Find(slots[i]);
                if (info != nullptr) strncpy_s(c.name[i], info->name.c_str(), _TRUNCATE);
            }
            *out = c;
            return true;
        }
        return false;
    }

    std::vector<uint64_t> Lists() const {
        std::lock_guard lock(mu_);
        return lists_;
    }

private:
    mutable std::mutex mu_;
    std::vector<uint64_t> lists_;
};

}  // namespace d3hud
