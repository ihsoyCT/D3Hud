// Finds the wallet table (gold, blood shards, crafting materials; see core/Wallet.h) in the game's memory and
// reads it. The table is found by shape - 22 records of 24 bytes with ids 0, 1, 2, ... - and its address is kept;
// the shape is checked on every read, so a moved or freed table is noticed and searched for again.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#include "Process.h"
#include "SharedScan.h"
#include "Wallet.h"

namespace d3hud {

class WalletScan : public ChunkMatcher {
public:
    size_t tail() const override { return kWalletBytes; }
    void Match(const uint8_t* data, size_t n, uint64_t addr, size_t chunkSize) override {
        const size_t limit = n < chunkSize ? n : chunkSize;
        for (size_t o = 0; o + kWalletBytes <= n && o < limit; o += 8) {
            // cheap test first: the id of the second record (the first one's is zero, like most of the memory)
            uint32_t id;
            memcpy(&id, data + o + kWalletRecord, 4);
            if (id == 1 && LooksLikeWallet(data + o)) hits_.push_back(addr + o);
        }
    }
    const std::vector<uint64_t>& hits() const { return hits_; }

private:
    std::vector<uint64_t> hits_;
};

class WalletTable {
public:
    // One pass over private memory. The game keeps several tables (see Read): all are kept. Returns the number found.
    int Discover(const Process& proc) {
        WalletScan scan;
        SharedSweep(proc, {&scan});
        SetBases(scan.hits());
        return static_cast<int>(scan.hits().size());
    }

    void SetBases(std::vector<uint64_t> bases) {
        std::lock_guard lock(mu_);
        bases_ = std::move(bases);
    }

    // False when no known address holds a table.
    [[nodiscard]] bool Read(const Process& proc, WalletSnapshot* out) const {
        // The game keeps a table per player slot (eight, evenly spaced; the others are empty): the first one that
        // holds anything is ours. When none does, that is the answer: a new character owns nothing yet.
        uint8_t buf[kWalletBytes];
        bool any = false;
        for (uint64_t b : Bases()) {
            if (!proc.Read(b, buf, sizeof(buf)) || !LooksLikeWallet(buf)) continue;
            WalletSnapshot w;
            DecodeWallet(buf, &w);
            const bool ours = !WalletIsEmpty(w);
            if (!any || ours) {
                *out = w;
                any = true;
            }
            if (ours) break;
        }
        return any;
    }

    std::vector<uint64_t> Bases() const {
        std::lock_guard lock(mu_);
        return bases_;
    }

    bool known() const {
        std::lock_guard lock(mu_);
        return !bases_.empty();
    }

private:
    mutable std::mutex mu_;
    std::vector<uint64_t> bases_;
};

}  // namespace d3hud
