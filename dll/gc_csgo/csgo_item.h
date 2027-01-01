// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include "csgo_item_schema_const.h"
#include "csgo_constants.h"

#include <csgo/csgo_gcmessages.pb.h>

namespace gbe::csgo {
using namespace gamecoordinator::csgo;

class ItemSchema;
class KeyValue;
class KeyValueWrite;

constexpr uint32_t HighItemIdFromAccountId(uint32_t accountId) {
    constexpr uint32_t mask = static_cast<uint32_t>(ItemIdDefaultItemMask >> 32);
    return (accountId & mask) == mask ? (accountId & ~mask) : accountId;
}

// mix the account id into item ids to avoid collisions in multiplayer games
constexpr uint64_t ComposeItemId(uint32_t accountId, uint32_t lowId) {
    return (static_cast<uint64_t>(HighItemIdFromAccountId(accountId)) << 32) | lowId;
}

struct DefaultEquip {
    DefaultEquip(uint32_t def, uint32_t cls, uint32_t slot) : defIndex(def), classId(cls), slotId(slot) {}
    uint32_t defIndex;
    uint32_t classId;
    uint32_t slotId;
};

using ItemAttributeValue = std::variant<float, uint32_t, std::string>;

class ItemAttribute {
  public:
    ItemAttribute(AttributeDefIndex defIndex, ItemAttributeValue value)
        : m_defIndex{defIndex}, m_value{std::move(value)} {}

    AttributeDefIndex DefIndex() const { return m_defIndex; }

    const ItemAttributeValue &Value() const { return m_value; }
    ItemAttributeValue &Value() { return m_value; }

    template <typename T> T ValueAs() const {
        const T *value = std::get_if<T>(&m_value);
        if (!value) {
            // almost certainly a programmer error
            return T{};
        }

        return *value;
    }

  private:
    AttributeDefIndex m_defIndex;
    ItemAttributeValue m_value;
};

class ItemEquip {
  public:
    ItemEquip(uint32_t equipClass, uint32_t equipSlot) : m_class{equipClass}, m_slot{equipSlot} {}

    uint32_t Class() const { return m_class; }
    uint32_t Slot() const { return m_slot; }

  private:
    uint32_t m_class;
    uint32_t m_slot;
};

struct ItemDesc {
    uint32_t inventory;
    ItemDefIndex defIndex;
    uint32_t level;
    Quality quality;
    uint32_t flags;
    uint32_t origin;
    bool inUse;
    Rarity rarity;
    std::vector<ItemAttribute> attributes;
    std::vector<ItemEquip> equips;
};

class Item {
  public:
    // used on init
    Item(uint32_t lowId, uint32_t accountId, const KeyValue &kv, const ItemSchema &itemSchema);

    // used by InventoryModify to create items
    Item(uint32_t lowId, ItemDesc &&desc);

    uint64_t FullIdFor(uint32_t accountId) const { return ComposeItemId(accountId, m_lowId); }

    // serialization...
    void ToKeyValue(KeyValueWrite &kv) const;
    void ToCSOEconItem(CSOEconItem &item, uint32_t accountId, const ItemSchema &itemSchema,
                       bool oldProtocol) const;
    void ToEconItemPreviewDataBlock(CEconItemPreviewDataBlock &block, uint32_t accountId) const;

    uint32_t LowId() const { return m_lowId; }
    const ItemDesc &GetDesc() const { return m_desc; }

    ItemDefIndex DefIndex() const { return m_desc.defIndex; }
    Rarity GetRarity() const { return m_desc.rarity; }

    bool HasEquips() const { return !m_desc.equips.empty(); }

    bool HasAttribute(AttributeDefIndex defIndex) const {
        for (const ItemAttribute &attribute : m_desc.attributes) {
            if (attribute.DefIndex() == defIndex) {
                return true;
            }
        }

        return false;
    }

    template <typename T> T GetAttributeValue(AttributeDefIndex defIndex) const {
        for (const ItemAttribute &attribute : m_desc.attributes) {
            if (attribute.DefIndex() == defIndex) {
                return attribute.ValueAs<T>();
            }
        }

        return T{};
    }

  private:
    friend class InventoryModify;

    const uint32_t m_lowId;
    ItemDesc m_desc{};
};

} // namespace gbe::csgo
