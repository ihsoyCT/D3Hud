#include "SnoTable.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_set>

#include "GroundEffects.h"

namespace d3hud {

// case-insensitive
static bool Contains(const std::string& haystack, const char* needle) {
    std::string h = haystack, n = needle;
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return h.find(n) != std::string::npos;
}

bool SnoTable::Load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream row(line);
        std::string sno, name, subtype, mobility, kind;
        if (!std::getline(row, sno, '\t') || !std::getline(row, name, '\t') ||
            !std::getline(row, subtype, '\t') || !std::getline(row, mobility, '\t') ||
            !std::getline(row, kind, '\t'))
            continue;
        table_[static_cast<uint32_t>(strtoul(sno.c_str(), nullptr, 10))] = {name, kind};
    }
    return !table_.empty();
}

const SnoInfo* SnoTable::Find(uint32_t sno) const {
    auto it = table_.find(sno);
    return it == table_.end() ? nullptr : &it->second;
}

bool ItemNameTable::Load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream row(line);
        std::string gbid, sno, type, code, name, setGbid;
        if (!std::getline(row, gbid, '\t') || !std::getline(row, sno, '\t') ||
            !std::getline(row, type, '\t') || !std::getline(row, code, '\t') ||
            !std::getline(row, name, '\t'))
            continue;
        std::string width, height;  // optional columns
        std::getline(row, setGbid, '\t');
        std::getline(row, width, '\t');
        std::getline(row, height, '\t');
        const bool inSet = !setGbid.empty() && strtoul(setGbid.c_str(), nullptr, 10) != 0xFFFFFFFFul;
        const unsigned long h = height.empty() ? 2 : strtoul(height.c_str(), nullptr, 10);
        table_[static_cast<uint32_t>(strtoul(gbid.c_str(), nullptr, 10))] = {
            name, type, inSet, static_cast<uint8_t>(h == 1 ? 1 : 2), inSet || Contains(code, "unique"), code};
    }
    return !table_.empty();
}

std::unordered_set<uint32_t> ItemNameTable::LegendaryGbids() const {
    std::unordered_set<uint32_t> out;
    for (const auto& [gbid, info] : table_)
        if (info.legendary) out.insert(gbid);
    return out;
}

const ItemNameInfo* ItemNameTable::Find(uint32_t gbid) const {
    auto it = table_.find(gbid);
    return it == table_.end() ? nullptr : &it->second;
}

bool IsBonusDrop(const std::string& type, const std::string& name) {
    if (type == "GeneralUtility" || type == "DemonicKey" || type == "UpgradeableJewel") return true;
    return type == "CraftingReagent" && name.rfind("Key of ", 0) == 0;  // realm keys (Key of War, ...)
}

// The actors elite affixes and a few monsters leave on the ground, by name. The list is the user's (the groundeffects
// plugin's setting, see GroundEffects.h) and starts as the built-in one; all of the default names are rejected by the other
// rules (helpers, effects, props), so a name listed here wins over them.
using NameSet = std::unordered_set<std::string>;

static std::shared_ptr<const NameSet> MakeNames(const std::vector<std::string>& names) {
    auto set = std::make_shared<NameSet>();
    for (std::string n : names) {
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        set->insert(std::move(n));
    }
    return set;
}

static std::atomic<std::shared_ptr<const NameSet>>& GroundNames() {
    static std::atomic<std::shared_ptr<const NameSet>> names = [] {
        std::vector<std::string> defaults;
        for (const GroundEffectSpec& s : ParseGroundEffects(kDefaultGroundEffects)) defaults.push_back(s.name);
        return MakeNames(defaults);
    }();
    return names;
}

void SetGroundEffectNames(const std::vector<std::string>& names) { GroundNames().store(MakeNames(names)); }

static bool IsMonsterGroundEffect(const std::string& name) {
    const std::shared_ptr<const NameSet> names = GroundNames().load();
    if (names->empty()) return false;
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return names->count(lower) != 0;
}

bool IsNecromancerCorpse(const std::string& name) { return name == "P6_Necro_Corpse_Flesh"; }

bool ClassifyActor(const std::string& snoKind, const std::string& name, bool hasAcd, bool dead,
                   ActorKind* out) {
    if (IsMonsterGroundEffect(name)) {
        if (snoKind == "Monster" && dead) return false;  // the pulse / sweep helpers are monsters: no corpses
        *out = ActorKind::GroundEffect;
        return true;
    }
    // invisible server prop marking where a greater rift pylon may spawn
    if (name == "MarkerLocation_TieredRiftPylon") {
        *out = ActorKind::PylonSpawn;
        return true;
    }
    if (snoKind == "Player") {
        *out = ActorKind::Player;
        return hasAcd;
    }
    if (snoKind == "Monster") {
        // corpses: the game clears a monster's acd link when it dies
        if (dead) return false;
        // allies, invisible helpers, affix effects (frozen pulse etc.), voice-over
        // triggers and portal spawners are monster actors as well
        for (const char* skip : {"Generic_Proxy", "Hireling", "_pet_", "Follower", "MonsterAffix",
                                 "Voiceover", "PortalSpawner"})
            if (Contains(name, skip)) return false;
        // town vendors are named A2_UniqueVendor_*: "Unique" there is not a unique monster
        const bool vendor = Contains(name, "Vendor");
        *out = !vendor && (Contains(name, "Boss") || Contains(name, "Unique")) ? ActorKind::Boss : ActorKind::Trash;
        return true;
    }
    if (snoKind == "Gizmo") {
        if (IsNecromancerCorpse(name)) {
            *out = ActorKind::GroundEffect;
            return true;
        }
        if (Contains(name, "Shrine")) {
            // rift pylons are named x1_LR_Shrine_* ("*_ChainPylon" gizmos are act 3 props)
            *out = Contains(name, "LR_Shrine") ? ActorKind::Pylon : ActorKind::Shrine;
            return true;
        }
        if (Contains(name, "Chest")) {
            *out = ActorKind::Chest;
            return true;
        }
        if (Contains(name, "Portal")) {
            *out = ActorKind::Portal;
            return true;
        }
        return false;
    }
    // The Oculus Ring's circle and the Altar of Rites circles share this effect (colour variants: _blue, _teal, ...).
    // Found with Reader --nearby; effects are not kept otherwise, so each kind we want is named here.
    if (snoKind == "ClientEffect" && Contains(name, "itemPassive_unique_ring_017_dome")) {
        *out = ActorKind::GroundEffect;
        return true;
    }
    if (snoKind == "Item" && Contains(name, "rifts_orb")) {
        // the orbs that fill the rift progress bar: shown even without an ACD (they are not items)
        *out = Contains(name, "tiered") ? ActorKind::RiftOrbTiered : ActorKind::RiftOrb;
        return true;
    }
    if (snoKind == "Item") {
        if (!hasAcd) return false;
        *out = Contains(name, "HealthGlobe") ? ActorKind::Globe : ActorKind::GroundItem;
        return true;
    }
    return false;
}

}  // namespace d3hud
