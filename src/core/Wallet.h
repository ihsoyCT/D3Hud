// The account's counters the game keeps in one small table: gold, blood shards and the crafting materials
// (the numbers in the game's material panel). Pure decoding; the reader finds the table in memory (WalletTable).
//
// Layout (measured, see analysis/ENGINE_MINING.md): 22 records of 24 bytes, record k = currency id k:
//   +0x00 u64 currency id   +0x08 u64 amount   +0x10 u64 0
// id 0 gold, 1 blood shards, 3..12 the ten materials below in the panel's order, 13..15 Vial of Putridness, Idol of Terror,
// Heart of Fright (their order among the three is a guess), 16 Leoric's Regret (a guess), 20 Greater Rift Keystones,
// 21 Primordial Ashes; 2 and 17..19 are not known (zero).
#pragma once

#include <cstddef>
#include <cstdint>

namespace d3hud {

enum class Material : uint8_t {
    ReusableParts, ArcaneDust, VeiledCrystal, DeathsBreath, ForgottenSoul,
    KhanduranRune, CaldeumNightshade, ArreatWarTapestry, CorruptedAngelFlesh, WestmarchHolyWater,
    PrimordialAshes, GreaterRiftKeystone,
    VialOfPutridness, IdolOfTerror, HeartOfFright, LeoricsRegret,  // the Hellfire ring materials, ids 13..16
    Count,
};
constexpr int kMaterialCount = static_cast<int>(Material::Count);
constexpr int kMaterialSlots = 16;  // room in the snapshot

// Lower case key for plugins ("reusable_parts"), "" for an index out of range.
const char* MaterialKey(int index);

// In the snapshot (trivially copyable). valid = 0: the reader has not found the table (yet).
struct WalletSnapshot {
    uint64_t gold = 0;
    uint32_t bloodShards = 0;
    uint32_t valid = 0;
    uint32_t materials[kMaterialSlots] = {};
};

constexpr size_t kWalletRecord = 24;
constexpr size_t kWalletRecords = 22;  // ids 0..21
constexpr size_t kWalletBytes = kWalletRecord * kWalletRecords;

// Does a table begin at `p` (>= kWalletBytes readable bytes)? Every id is in its place, every third word is zero, and every
// amount but gold fits in 32 bits. All of it is needed: the game also has lists of addresses that are numbered 0, 1, 2, ... in
// records of the same size. One with 20 entries passed for a table when only the first twelve ids were checked.
bool LooksLikeWallet(const uint8_t* p);

// Decode a table that LooksLikeWallet.
void DecodeWallet(const uint8_t* p, WalletSnapshot* out);

// Nothing in it at all: a new character, or the table of a player slot that is not ours.
bool WalletIsEmpty(const WalletSnapshot& w);

}  // namespace d3hud
