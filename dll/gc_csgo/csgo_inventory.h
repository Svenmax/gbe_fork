// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include "csgo_constants.h"
#include "csgo_item.h"
#include "csgo_item_schema.h"
#include <csgo/csgo_gcmessages.pb.h>

struct Econ_Item;

namespace gbe::csgo {
using namespace gamecoordinator::csgo;

class GCConfig;
class InventoryModify;
struct InventoryChangeMessages;
struct SOCacheMessages;

struct SOCacheState {
    bool subscribed{};
    std::unordered_set<uint64_t> items;
};

class Inventory {
  public:
    Inventory(uint64_t steamId, const GCConfig &config, fs::path path);
    void SetOldProtocol(bool oldProtocol) { m_oldProtocol = oldProtocol; }
    bool Preview(uint64_t id, CEconItemPreviewDataBlock &block);
    bool IsEquipped(uint64_t id);
    void GenerateCosmetics();
    void ImportLegacy(const std::vector<Econ_Item> &items, bool compactIds);
    void BuildCacheSubscription(CMsgSOCacheSubscribed &message, int level, bool server);

    InventoryChangeMessages EquipItem(uint64_t itemId, uint32_t classId, uint32_t slotId);
    InventoryChangeMessages RemoveItem(uint64_t itemId);
    InventoryChangeMessages UseItem(uint64_t itemId);
    InventoryChangeMessages UnlockCrate(uint64_t crateId, uint64_t keyId);
    InventoryChangeMessages ApplySticker(const CMsgApplySticker &message);
    InventoryChangeMessages ScrapeSticker(const CMsgApplySticker &message);
    InventoryChangeMessages IncrementKillCountAttribute(uint64_t itemId, uint32_t amount);
    InventoryChangeMessages NameItem(uint64_t nameTagId, uint64_t itemId, std::string_view name);
    InventoryChangeMessages NameBaseItem(uint64_t nameTagId, uint32_t defIndex, std::string_view name);
    InventoryChangeMessages RemoveItemName(uint64_t itemId);
    InventoryChangeMessages LoadCasketContents(uint64_t casketId);
    InventoryChangeMessages CasketItemAdd(uint64_t casketId, uint64_t itemId);
    InventoryChangeMessages CasketItemExtract(uint64_t casketId, uint64_t itemId);
    InventoryChangeMessages CraftItem(const std::vector<uint64_t> &inputItemIds, uint64_t &outputItemId);

    InventoryChangeMessages SetItemPositions(const CMsgSetItemPositions &message,
                                             std::vector<CMsgItemAcknowledged> &acknowledgements);

  private:
    uint32_t AccountId() const;

    // increment version, build messages for the game, write to file
    InventoryChangeMessages
    FinishChanges(InventoryModify &modify,
                  std::optional<EGCItemCustomizationNotification> customizationType = std::nullopt,
                  std::initializer_list<uint64_t> customizationItemIds = {});

    void BuildSOCacheMessages(const InventoryModify &modify, SOCacheMessages &messages);

    // allocates an unique low item id
    // pass zero as lowItemId if you don't want a specific one
    uint32_t GetLowItemId(uint32_t lowItemId);

    // used to create items from inventory.txt
    void CreateItem(uint32_t lowId, const KeyValue &kv);

    // used to create items at runtime
    Item &CreateItem(InventoryModify &modify, ItemDesc &&desc);

    // find an existing item by id, returns nullptr if not found
    Item *FindItem(uint64_t itemId);

    void ReadFromFile();
    void WriteToFile() const;

    bool EquipItem(InventoryModify &modify, uint64_t itemId, uint32_t classId, uint32_t slotId);
    bool UnequipItem(InventoryModify &modify, uint64_t itemId);
    void UnequipItem(InventoryModify &modify, uint32_t classId, uint32_t slotId);

    bool DestroyItemById(InventoryModify &modify, uint64_t itemId);
    void DestroyItem(InventoryModify &modify, Item *item);

    // helpers for serializing items to CMsgSOMultipleObjects and CMsgSOSingleObject
    void AddToMultipleObjects(CMsgSOMultipleObjects &message, SOTypeId type,
                              const google::protobuf::MessageLite &object);
    void ToSingleObject(CMsgSOSingleObject &message, SOTypeId type, const google::protobuf::MessageLite &object);

    const GCConfig &m_config;
    fs::path m_path;
    bool m_canWrite{true};
    const uint64_t m_steamId;
    ItemSchema m_itemSchema;
    bool m_oldProtocol{false};
    uint32_t m_lastLowItemId{};
    uint64_t m_version{1};
    std::unordered_map<uint64_t, Item> m_items;
    std::vector<DefaultEquip> m_defaultEquips;

    SOCacheState m_clientCache;
};

} // namespace gbe::csgo
