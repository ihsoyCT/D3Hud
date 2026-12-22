// Kanai's Cube crafting automation: the rules and the pure decisions (which items, enough materials, which page).
// The executor that sends the mouse clicks is CubeRunner (overlay). Only one recipe so far: "Upgrade Rare Item"
// (a rare of level 70 becomes a legendary of the same type). Pure logic, no game access.
//
// How the recipe is done by hand: right-click the rare in the backpack (it moves into the cube), "Fill" takes the
// materials, "Transmute" does it; the dialog then shows the result until the page changes, so the runner flips one page
// forward and back. An item that is back in the backpack after that was refused by the game (a rare below level 70).
#pragma once

#include <cstdint>
#include <unordered_set>

#include "Salvage.h"
#include "Snapshot.h"
#include "Wallet.h"

namespace d3hud {

// What one "Upgrade Rare" transmute costs (the game's recipe page 3).
constexpr uint32_t kUpgradeCostDeathsBreath = 25;
constexpr uint32_t kUpgradeCostReusableParts = 50;
constexpr uint32_t kUpgradeCostArcaneDust = 50;
constexpr uint32_t kUpgradeCostVeiledCrystal = 50;

struct CubeRules {
    int maxPerRun = 100;         // transmutes per run (0 = no limit)
    int extraDelayMs = 0;        // added to every wait: slower machines or a laggy connection
    bool confirm = true;         // the cube button needs a second click before a run starts
    bool protectArmory = true;   // never upgrade (destroy) an item that is in an Armory loadout
    // The recipe page's signature as the reader sees it (UiLayout::cubePageSig), learned by the user once: the
    // page number is text we cannot read. {0, 0} = not learned, the runner refuses to start.
    uint32_t upgradeSig[2] = {0, 0};
};

inline bool CubeSigKnown(const uint32_t sig[2]) { return sig[0] != 0 || sig[1] != 0; }

// The recipe page that is shown is the one the user taught us.
inline bool CubePageIs(const UiLayout& ui, const uint32_t sig[2]) {
    return CubeSigKnown(sig) && ui.cubeRecipesOpen && ui.cubePageSig[0] == sig[0] && ui.cubePageSig[1] == sig[1];
}

// What decides about an item: the cube's own rules, and the safe area and the "never" lists of the salvage. The upgrade
// destroys the rare just like the anvil does, so what the user keeps from one is kept from the other. The rarities ticked
// for the salvage do not count here: whoever keeps rares from the anvil may well be saving them for the cube.
struct CubeKeep {
    const CubeRules& rules;
    const SafeArea& safe;
    const SalvageRules& salvage;
};

// May this backpack item go into "Upgrade Rare"? Conservative: only an identified, single, ordinary rare that is not
// protected. The game itself refuses what is below its level limit; the runner then sees the item come back.
inline bool IsUpgradeRareCandidate(const ItemSnapshot& it, const CubeKeep& keep,
                                   const std::unordered_set<uint64_t>& rejected) {
    if (it.location != kItemLocationBackpack) return false;
    if (it.rarity != ItemRarity::Rare || !it.identified) return false;
    if (it.stack > 1 || it.bonus != 0) return false;
    if (it.verdict == SalvageVerdict::Keep) return false;  // somebody has already decided to keep it
    if (IsOffLimits(it, keep.safe, keep.salvage)) return false;
    if (keep.rules.protectArmory && it.armory != 0) return false;
    return rejected.count(it.id) == 0;
}

// Transmutes the wallet pays for right now; 0 when the wallet is not read (never guess that there is enough).
inline int UpgradeRareAffordable(const WalletSnapshot& w) {
    if (!w.valid) return 0;
    auto m = [&](Material k) { return w.materials[static_cast<int>(k)]; };
    uint32_t n = m(Material::DeathsBreath) / kUpgradeCostDeathsBreath;
    const uint32_t a = m(Material::ReusableParts) / kUpgradeCostReusableParts;
    const uint32_t b = m(Material::ArcaneDust) / kUpgradeCostArcaneDust;
    const uint32_t c = m(Material::VeiledCrystal) / kUpgradeCostVeiledCrystal;
    if (a < n) n = a;
    if (b < n) n = b;
    if (c < n) n = c;
    return static_cast<int>(n > 100000 ? 100000 : n);
}

inline int CountUpgradeCandidates(const ItemSnapshot* items, int count, const CubeKeep& keep,
                                  const std::unordered_set<uint64_t>& rejected) {
    int n = 0;
    for (int i = 0; i < count; ++i) n += IsUpgradeRareCandidate(items[i], keep, rejected);
    return n;
}

}  // namespace d3hud
