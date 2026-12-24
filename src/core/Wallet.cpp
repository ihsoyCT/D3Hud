#include "Wallet.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace d3hud {

namespace {

uint64_t Word(const uint8_t* p, size_t record, size_t byteOffset) {
    uint64_t v;
    memcpy(&v, p + record * kWalletRecord + byteOffset, 8);
    return v;
}

uint64_t Amount(const uint8_t* p, size_t record) { return Word(p, record, 0x08); }

constexpr size_t kGoldRecord = 0;
constexpr size_t kBloodShardRecord = 1;
constexpr size_t kMaterialRecord[kMaterialCount] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 21, 20, 13, 14, 15, 16};

}  // namespace

const char* MaterialKey(int index) {
    static const char* const kKeys[kMaterialCount] = {
        "reusable_parts", "arcane_dust",        "veiled_crystal",       "deaths_breath",
        "forgotten_soul", "khanduran_rune",     "caldeum_nightshade",   "arreat_war_tapestry",
        "corrupted_angel_flesh", "westmarch_holy_water", "primordial_ashes", "greater_rift_keystone",
        "vial_of_putridness", "idol_of_terror", "heart_of_fright", "leorics_regret",
    };
    return index >= 0 && index < kMaterialCount ? kKeys[index] : "";
}

bool LooksLikeWallet(const uint8_t* p) {
    for (size_t k = 0; k < kWalletRecords; ++k) {
        if (Word(p, k, 0x00) != k || Word(p, k, 0x10) != 0) return false;
        if (k != kGoldRecord && Amount(p, k) > UINT32_MAX) return false;  // an address, not an amount
    }
    return true;
}

void DecodeWallet(const uint8_t* p, WalletSnapshot* out) {
    *out = WalletSnapshot{};
    out->gold = Amount(p, kGoldRecord);
    out->bloodShards = static_cast<uint32_t>(Amount(p, kBloodShardRecord));
    for (int i = 0; i < kMaterialCount; ++i) out->materials[i] = static_cast<uint32_t>(Amount(p, kMaterialRecord[i]));
    out->valid = 1;
}

bool WalletIsEmpty(const WalletSnapshot& w) {
    return w.gold == 0 && w.bloodShards == 0 &&
           std::all_of(std::begin(w.materials), std::end(w.materials), [](uint32_t n) { return n == 0; });
}

}  // namespace d3hud
