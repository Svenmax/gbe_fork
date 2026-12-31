// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include "csgo_constants.h"
#include "csgo_item_schema_const.h"

namespace gbe::csgo {

class ItemSchema;

struct ItemDesc;
struct LootListItem;
struct LootList;

class CaseOpening {
  public:
    CaseOpening(const ItemSchema &itemSchema);

    bool SelectItemFromCrate(ItemDefIndex crateDefIndex, ItemDesc &desc);

    bool SelectItemsFromLootList(const LootList &lootList, bool forceStatTrak, ItemOrigin origin,
                                 UnacknowledgedType unacknowledgedType, std::vector<ItemDesc> &descs);

  private:
    const LootListItem *SelectLootListItem(const std::vector<const LootListItem *> &sortedItems);
    bool ShouldMakeStatTrak(const LootListItem &item, const LootList &lootList, bool containsUnusuals);

    const ItemSchema &m_itemSchema;
};

} // namespace gbe::csgo
