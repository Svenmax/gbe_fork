// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_inventory_modify.h"

namespace gbe::csgo {

void InventoryModify::MarkItemCreated(uint32_t lowId) {
    auto existing = m_itemChanges.find(lowId);
    if (existing != m_itemChanges.end()) {
        return;
    }

    m_itemChanges.try_emplace(lowId, ItemChangeType::Created);
}

void InventoryModify::MarkItemDestroyed(uint32_t lowId) {
    auto existing = m_itemChanges.find(lowId);
    if (existing == m_itemChanges.end()) {
        m_itemChanges.try_emplace(lowId, ItemChangeType::Destroyed);
        return;
    }

    switch (existing->second) {
    case ItemChangeType::Created:
        m_itemChanges.erase(existing);
        return;

    case ItemChangeType::Updated:
        existing->second = ItemChangeType::Destroyed;
        return;

    default:
        break;
    }
}

void InventoryModify::MarkDefaultEquipChanged(const DefaultEquip &defaultEquip) {
    for (DefaultEquip &existing : m_defaultEquipChanges) {
        if (existing.classId == defaultEquip.classId && existing.slotId == defaultEquip.slotId) {
            existing = defaultEquip;
            return;
        }
    }

    m_defaultEquipChanges.push_back(defaultEquip);
}

// for setting item positions...
void InventoryModify::SetItemInventory(Item &item, uint32_t inventory) {
    if (item.m_desc.inventory != inventory) {
        item.m_desc.inventory = inventory;
        MarkUpdatedInternal(item.m_lowId);
    }
}

void InventoryModify::SetItemAttribute(Item &item, AttributeDefIndex defIndex, ItemAttributeValue value) {
    for (ItemAttribute &attribute : item.m_desc.attributes) {
        if (attribute.DefIndex() == defIndex) {
            if (attribute.Value() != value) {
                attribute.Value() = std::move(value);
                MarkUpdatedInternal(item.m_lowId);
            }

            return;
        }
    }

    item.m_desc.attributes.emplace_back(defIndex, std::move(value));
    MarkUpdatedInternal(item.m_lowId);
}

AttributeIncrement InventoryModify::IncrementItemAttribute(Item &item, AttributeDefIndex defIndex, int amount,
                                                           uint32_t max) {
    for (ItemAttribute &attribute : item.m_desc.attributes) {
        if (attribute.DefIndex() == defIndex) {
            uint32_t *value = std::get_if<uint32_t>(&attribute.Value());
            if (!value) {
                return AttributeIncrement::NoAttribute;
            }

            int64_t newValue = static_cast<int64_t>(*value) + amount;
            if (newValue < 0 || newValue > max) {
                return AttributeIncrement::OutOfRange;
            }

            *value = static_cast<uint32_t>(newValue);
            MarkUpdatedInternal(item.m_lowId);
            return AttributeIncrement::Ok;
        }
    }

    return AttributeIncrement::NoAttribute;
}

AttributeIncrement InventoryModify::IncrementItemAttribute(Item &item, AttributeDefIndex defIndex, float amount,
                                                           float min, float max) {
    for (ItemAttribute &attribute : item.m_desc.attributes) {
        if (attribute.DefIndex() == defIndex) {
            float *value = std::get_if<float>(&attribute.Value());
            if (!value) {
                return AttributeIncrement::NoAttribute;
            }

            float newValue = *value + amount;
            if (newValue < min || newValue > max) {
                return AttributeIncrement::OutOfRange;
            }

            *value = newValue;
            MarkUpdatedInternal(item.m_lowId);
            return AttributeIncrement::Ok;
        }
    }

    return AttributeIncrement::NoAttribute;
}

void InventoryModify::RemoveItemAttributes(Item &item, std::initializer_list<AttributeDefIndex> types) {
    auto predicate = [types](const ItemAttribute &attribute) {
        return std::find(types.begin(), types.end(), attribute.DefIndex()) != types.end();
    };

    if (EraseIf(item.m_desc.attributes, predicate)) {
        MarkUpdatedInternal(item.m_lowId);
    }
}

void InventoryModify::AddItemEquip(Item &item, uint32_t classId, uint32_t slotId) {
    item.m_desc.equips.emplace_back(classId, slotId);
    MarkUpdatedInternal(item.m_lowId);
}

void InventoryModify::RemoveItemEquips(Item &item) {
    if (!item.m_desc.equips.empty()) {
        item.m_desc.equips.clear();
        MarkUpdatedInternal(item.m_lowId);
    }
}

void InventoryModify::RemoveItemEquip(Item &item, uint32_t classId, uint32_t slotId) {
    auto predicate = [classId, slotId](const ItemEquip &equip) {
        return equip.Class() == classId && equip.Slot() == slotId;
    };

    if (EraseIf(item.m_desc.equips, predicate)) {
        MarkUpdatedInternal(item.m_lowId);
    }
}

void InventoryModify::MarkUpdatedInternal(uint32_t lowId) {
    m_itemChanges.try_emplace(lowId, ItemChangeType::Updated);
}

} // namespace gbe::csgo
