// Actor SNO table (analysis/sno_actors.tsv: sno, name, subtype, mobility, kind)
// and the mapping from SNO kind/name to the minimap's ActorKind.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Snapshot.h"

namespace d3hud {

struct SnoInfo {
    std::string name;
    std::string kind;  // Monster, Gizmo, Item, Player, ServerProp, ClientEffect, ...
};

class SnoTable {
public:
    [[nodiscard]] bool Load(const std::filesystem::path& path);
    const SnoInfo* Find(uint32_t sno) const;
    size_t size() const { return table_.size(); }
    std::unordered_set<uint32_t> Ids() const {
        std::unordered_set<uint32_t> ids;
        for (const auto& kv : table_) ids.insert(kv.first);
        return ids;
    }

private:
    std::unordered_map<uint32_t, SnoInfo> table_;
};

// Item display names (analysis/items_gbid.tsv: gbid, sno, type, code, name,
// set_gbid), keyed by the GBID stored in an item's ACD (+0xB4).
struct ItemNameInfo {
    std::string name;    // English display name, e.g. "Guardian's Gaze"
    std::string type;    // item type, e.g. "Helm", "HandXbow"
    bool inSet = false;  // set_gbid != -1 (e.g. Guardian's Jeopardy, Unhallowed Essence)
    uint8_t height = 2;  // grid cells tall (columns width, height; rings/amulets/belts/gems 1)
    // legendary and set items: the internal code contains "unique", in either case (P1_Unique_Boots_010 as well as
    // P42_handXbow_norm_unique_03), or the item belongs to a set (P6_Necro_Set_1_Helm)
    bool legendary = false;
    std::string code;    // internal code, e.g. "HoradricCacheA3Hard" (the tag on bounty bags comes from it)
};

class ItemNameTable {
public:
    [[nodiscard]] bool Load(const std::filesystem::path& path);
    const ItemNameInfo* Find(uint32_t gbid) const;
    // the GBIDs of every legendary and set item (the Kanai's Cube list is recognised by holding these)
    std::unordered_set<uint32_t> LegendaryGbids() const;
    size_t size() const { return table_.size(); }

private:
    std::unordered_map<uint32_t, ItemNameInfo> table_;
};

// Pure (unit-tested): "bonus drops" worth logging besides legendary/set gear -
// Angelic Crucibles, Ramaladni's Gift, Hellforge Embers (GeneralUtility), demonic
// and realm keys, legendary gems (UpgradeableJewel).
bool IsBonusDrop(const std::string& itemType, const std::string& itemName);

// Pure (unit-tested): minimap kind for an actor, or false if it should not be drawn.
// Items need a game-state link (acd) — client-only copies are leftovers.
// `dead` hides corpses (RawActor::dead: the monster's acd link was cleared).
bool ClassifyActor(const std::string& snoKind, const std::string& name, bool hasAcd, bool dead,
                   ActorKind* out);

// Pure (unit-tested): a corpse a Necromancer's skills can use. The game makes this actor for each one and removes it when the
// corpse is used (see analysis/ENGINE_MINING.md). ClassifyActor calls it a GroundEffect.
bool IsNecromancerCorpse(const std::string& name);

// The names (any case) of the actors ClassifyActor calls ActorKind::GroundEffect; replaces the list in use (the built-in
// areas of kDefaultGroundEffects until this is called). Thread-safe.
void SetGroundEffectNames(const std::vector<std::string>& names);

}  // namespace d3hud
