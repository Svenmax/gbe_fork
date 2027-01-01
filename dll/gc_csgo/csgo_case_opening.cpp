// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_case_opening.h"
#include "csgo_config.h"
#include "csgo_item.h"
#include "csgo_item_schema.h"
#include "csgo_random.h"
#include <cmath>

namespace gbe::csgo {

struct RarityGroup {
    std::vector<const LootListItem *> items;
    float weight;
};

CaseOpening::CaseOpening(const ItemSchema &itemSchema) : m_itemSchema{itemSchema} {
}

// returns true if there are unusuals (stattrak able)
static bool GetLootListItems(const LootList &lootList, std::vector<const LootListItem *> &items) {

    bool unusuals = lootList.isUnusual;

    for (const LootList *other : lootList.subLists) {
        unusuals |= GetLootListItems(*other, items);
    }

    for (const LootListItem &item : lootList.items) {
        items.push_back(&item);
    }

    return unusuals;
}

static bool CompareRarity(const LootListItem *a, const LootListItem *b) {
    return a->CaseRarity() < b->CaseRarity();
}

bool CaseOpening::SelectItemFromCrate(ItemDefIndex crateDefIndex, ItemDesc &desc) {
    const LootList *lootList = m_itemSchema.GetCrateLootList(crateDefIndex);
    if (!lootList) {
        return false;
    }

    std::vector<ItemDesc> rewards;
    if (!SelectItemsFromLootList(*lootList, false, ItemOriginCrate, UnacknowledgedFoundInCrate, rewards)) {
        return false;
    }

    if (rewards.size() != 1)
        return false;
    desc = std::move(rewards.front());
    return true;
}

bool CaseOpening::SelectItemsFromLootList(const LootList &lootList, bool forceStatTrak, ItemOrigin origin,
                                          UnacknowledgedType unacknowledgedType, std::vector<ItemDesc> &descs) {
    if (lootList.items.empty() && lootList.subLists.empty())
        return false;
    forceStatTrak |= lootList.willProduceStatTrak;

    if (lootList.allEntriesAsAdditionalDrops) {
        for (const LootList *other : lootList.subLists) {
            if (!SelectItemsFromLootList(*other, forceStatTrak, origin, unacknowledgedType, descs)) {
                return false;
            }
        }

        for (const LootListItem &item : lootList.items) {
            ItemDesc desc{};
            if (!m_itemSchema.ItemDescForLootListItem(item, forceStatTrak, origin, unacknowledgedType, desc)) {
                return false;
            }

            descs.push_back(std::move(desc));
        }

        return true;
    }

    std::vector<const LootListItem *> lootListItems;
    lootListItems.reserve(32);
    bool containsUnusuals = GetLootListItems(lootList, lootListItems);

    // must be sorted for SelectLootListItem
    std::sort(lootListItems.begin(), lootListItems.end(), CompareRarity);

    const LootListItem *lootListItem = SelectLootListItem(lootListItems);
    if (!lootListItem) {
        return false;
    }

    bool statTrak = forceStatTrak || ShouldMakeStatTrak(*lootListItem, lootList, containsUnusuals);

    ItemDesc desc{};
    if (!m_itemSchema.ItemDescForLootListItem(*lootListItem, statTrak, origin, unacknowledgedType, desc)) {
        return false;
    }

    descs.push_back(std::move(desc));
    return true;
}

const LootListItem *CaseOpening::SelectLootListItem(const std::vector<const LootListItem *> &sortedItems) {
    if (sortedItems.size() == 1) {
        return sortedItems.front();
    }

    std::vector<RarityGroup> groups;
    groups.reserve(sortedItems.size());

    float totalWeight = 0;

    // group consecutive items of the same rarity
    for (auto first = sortedItems.begin(); first != sortedItems.end();) {
        Rarity rarity = (*first)->CaseRarity();

        auto last = first + 1;
        while (last != sortedItems.end() && (*last)->CaseRarity() == rarity) {
            last++;
        }

        float weight = m_itemSchema.config.GetRarityWeight(rarity);
        if (weight > 0)
            groups.push_back({{first, last}, weight});
        else
            weight = 0;
        totalWeight += weight;

        first = last;
    }

    if (!(totalWeight > 0) || !std::isfinite(totalWeight))
        return nullptr;
    float value = Random::Float(0.0f, totalWeight);
    float accum = 0.0f;

    for (const RarityGroup &group : groups) {
        accum += group.weight;
        if (value < accum) {
            return Random::Select(group.items);
        }
    }

    return groups.empty() ? nullptr : Random::Select(groups.back().items);
}

bool CaseOpening::ShouldMakeStatTrak(const LootListItem &item, const LootList &lootList, bool containsUnusuals) {
    if (lootList.willProduceStatTrak) {
        // must be stattrak
        return true;
    }

    if (!containsUnusuals) {
        // not a chance
        return false;
    }

    // unusual stattraks only valid below id 1000
    if (item.quality == Quality::Unusual && item.itemDefIndex >= ToEnum<ItemDefIndex>(1000u)) {
        return false;
    }

    // roll the dice
    return (Random::Uint32(1, 10) == 1);
}

} // namespace gbe::csgo
