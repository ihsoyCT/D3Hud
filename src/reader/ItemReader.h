// What one item is: its name and type by item id, and rarity, ancient rank, stack and the rest from its attribute group.
#pragma once

#include "AcdTable.h"
#include "AttribTable.h"
#include "Process.h"
#include "SnoTable.h"
#include "Snapshot.h"

namespace d3hud {

// Fills the identity, names and properties of one item, wherever it lies (location and grid cell are the caller's).
//
// False when its attributes are not known; the rarity is then Unknown, nothing may be decided about the item, and the
// caller has the game's attribute blocks searched again. That is so when no known block holds the item's group, and also
// when the block we know is one the game has freed since: such a block keeps the header of the group while the
// attributes in it are gone. "Nothing there" must not be read as "a common item, neither ancient nor primal": a primal
// would then pass every "keep" rule of the salvage.
[[nodiscard]] bool DescribeItem(const Process& proc, const AttribTable& attribs, const ItemNameTable& names,
                                const SnoInfo& info, const AcdItemRecord& r, ItemSnapshot* it);

}  // namespace d3hud
