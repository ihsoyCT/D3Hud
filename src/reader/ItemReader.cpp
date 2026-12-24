#include "ItemReader.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "ItemTags.h"
#include "Salvage.h"

namespace d3hud {

// Worn gear and legendaries have a quality, always. Other items may do without one (that a common item always has it was
// never measured), so for those a missing quality alone is no proof of a bad read.
static bool AlwaysHasQuality(const AcdItemRecord& r, const ItemNameInfo* n) {
    if (r.location >= 1 && r.location <= 13) return true;
    return n != nullptr && n->legendary && IsGearType(n->type.c_str());
}

bool DescribeItem(const Process& proc, const AttribTable& attribs, const ItemNameTable& names, const SnoInfo& info,
                  const AcdItemRecord& r, ItemSnapshot* it) {
    it->id = r.acd;
    it->snoId = r.sno;
    // display name by GBID; the internal SNO name if the table has no entry
    const ItemNameInfo* n = names.Find(r.gbid);
    if (n != nullptr) {
        strncpy_s(it->name, n->name.c_str(), _TRUNCATE);
        strncpy_s(it->typeName, n->type.c_str(), _TRUNCATE);
        it->height = n->height;
        it->bonus = IsBonusDrop(n->type, n->name) ? 1 : 0;
        if (n->type == "TreasureBag") strncpy_s(it->tag, HoradricCacheTag(n->code.c_str()).c_str(), _TRUNCATE);  // "A3: T10"
    } else {
        strncpy_s(it->name, info.name.c_str(), _TRUNCATE);
    }
    // properties from the item's attribute group; missing attributes mean 0
    uint32_t quality = 0, ancient = 0, unid = 0, augment = 0;
    uint32_t stackHi = 0, stackLo = 0;  // a stack of gems or materials: Hi << 32 | Lo
    attribs.Get(proc, r.attribGroup, kAttrAncientRank, &ancient);
    attribs.Get(proc, r.attribGroup, kAttrUnidentified, &unid);
    attribs.Get(proc, r.attribGroup, kAttrAugmentGemRank, &augment);
    attribs.Get(proc, r.attribGroup, kAttrItemStackQuantityHi, &stackHi);
    attribs.Get(proc, r.attribGroup, kAttrItemStackQuantityLo, &stackLo);
    // The quality is read last on purpose: a block that still has it now was in use while the others were read, so a
    // "no ancient rank" above was the truth and not the game freeing the block in between.
    const AttribTable::Result found = attribs.Get(proc, r.attribGroup, kAttrItemQualityLevel, &quality);
    const bool known = found == AttribTable::Result::Found ||
                       (found == AttribTable::Result::NotFound && !AlwaysHasQuality(r, n) &&
                        attribs.HasEntries(proc, r.attribGroup));
    if (!known) {
        it->identified = !r.unidentified;  // fallback: gear-only ACD flag
        it->rarity = ItemRarity::Unknown;  // not "Common": we simply don't know yet
        return false;
    }
    it->stack = stackHi != 0 ? 0xFFFFFFFFu : stackLo;
    it->rarity = RarityFromQuality(quality, n != nullptr && n->inSet);
    it->ancient = ancient == 1;
    it->primal = ancient >= 2;
    it->identified = unid != 1;
    it->augmentRank = static_cast<uint8_t>(std::min<uint32_t>(augment, 255));
    return true;
}

}  // namespace d3hud
