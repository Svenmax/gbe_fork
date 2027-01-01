// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_inventory.h"
#include "diag/gbe_diag_log.h"
#include "csgo_case_opening.h"
#include "csgo_config.h"
#include "csgo_inventory_messages.h"
#include "csgo_inventory_modify.h"
#include "csgo_keyvalue.h"
#include "csgo_random.h"

namespace gbe::csgo {

constexpr uint32_t SlotUnequip = 0xffff;

// get the full item id of the casket item is in
static uint64_t GetCasketId(const Item &item) {
    uint64_t low = item.GetAttributeValue<uint32_t>(AttributeDefIndex::CasketIdLow);
    uint64_t high = item.GetAttributeValue<uint32_t>(AttributeDefIndex::CasketIdHigh);
    return low ? ((high << 32) | low) : 0;
}

// helper, see ItemIdDefaultItemMask for more information
inline bool IsDefaultItemId(uint64_t itemId, uint32_t &defIndex, uint32_t &paintKitIndex) {
    if ((itemId & ItemIdDefaultItemMask) == ItemIdDefaultItemMask) {
        defIndex = itemId & 0xffff;
        paintKitIndex = (itemId >> 16) & 0xffff;
        return true;
    }

    return false;
}

inline void DefaultEquipToProto(CSOEconDefaultEquippedDefinitionInstanceClient &proto,
                                const DefaultEquip &defaultEquip, uint32_t accountId) {
    proto.set_account_id(accountId);
    proto.set_item_definition(defaultEquip.defIndex);
    proto.set_class_id(defaultEquip.classId);
    proto.set_slot_id(defaultEquip.slotId);
}

Inventory::Inventory(uint64_t steamId, const GCConfig &config, fs::path path)
    : m_config(config), m_path(std::move(path)), m_steamId(steamId), m_itemSchema(config) {
    ReadFromFile();
}

bool Inventory::Preview(uint64_t id, CEconItemPreviewDataBlock &block) {
    Item *item = FindItem(id);
    if (!item)
        return false;
    item->ToEconItemPreviewDataBlock(block, AccountId());
    // Inspect replies carry the raw float bits. Item acknowledgements use a wear tier.
    if (item->HasAttribute(AttributeDefIndex::TextureWear)) {
        const auto wear = item->GetAttributeValue<float>(AttributeDefIndex::TextureWear);
        uint32_t bits;
        std::memcpy(&bits, &wear, sizeof(bits));
        block.set_paintwear(bits);
    }
    return true;
}

bool Inventory::IsEquipped(uint64_t id) {
    Item *item = FindItem(id);
    return item && item->HasEquips() && !GetCasketId(*item);
}

InventoryChangeMessages Inventory::FinishChanges(InventoryModify &modify,
                                                 std::optional<EGCItemCustomizationNotification> customizationType,
                                                 std::initializer_list<uint64_t> customizationItemIds) {
    InventoryChangeMessages messages;

    messages.changed = modify.HasChanges();
    if (messages.changed)
        ++m_version;
    BuildSOCacheMessages(modify, messages.client);

    if (customizationType.has_value()) {
        messages.notification.mutable_item_id()->Assign(customizationItemIds.begin(), customizationItemIds.end());
        messages.notification.set_request(*customizationType);
    }

    if (messages.changed)
        WriteToFile();

    assert(!modify.m_finished);
    modify.m_finished = true;

    return messages;
}

void Inventory::BuildSOCacheMessages(const InventoryModify &modify, SOCacheMessages &messages) {
    auto &state = m_clientCache;
    if (!state.subscribed) {
        return;
    }

    for (auto [lowId, change] : modify.m_itemChanges) {
        uint64_t itemId = ComposeItemId(AccountId(), lowId);

        if (change == ItemChangeType::Destroyed) {
            assert(!FindItem(itemId));
            if (state.items.erase(itemId)) {
                CSOEconItem econItem;
                econItem.set_id(itemId);
                ToSingleObject(messages.destroyed.emplace_back(), SOTypeItem, econItem);
            }

            continue;
        }

        Item *item = FindItem(itemId);
        if (!item) {
            continue;
        }

        // don't add items that are created casketed (rio2022 caskets)
        if (GetCasketId(*item) && !state.items.count(itemId)) {
            continue;
        }

        CSOEconItem econItem;
        item->ToCSOEconItem(econItem, AccountId(), m_itemSchema, m_oldProtocol);

        if (state.items.insert(itemId).second) {
            ToSingleObject(messages.created.emplace_back(), SOTypeItem, econItem);
        } else {
            AddToMultipleObjects(messages.updated, SOTypeItem, econItem);
        }
    }

    for (const DefaultEquip &removed : modify.m_removedDefaults) {
        CSOEconDefaultEquippedDefinitionInstanceClient proto;
        DefaultEquipToProto(proto, removed, AccountId());
        ToSingleObject(messages.destroyed.emplace_back(), SOTypeDefaultEquippedDefinitionInstanceClient, proto);
    }

    for (const DefaultEquip &defaultEquip : modify.m_defaultEquipChanges) {
        CSOEconDefaultEquippedDefinitionInstanceClient proto;
        DefaultEquipToProto(proto, defaultEquip, AccountId());

        ToSingleObject(messages.created.emplace_back(), SOTypeDefaultEquippedDefinitionInstanceClient, proto);
    }
}

void Inventory::AddToMultipleObjects(CMsgSOMultipleObjects &message, SOTypeId type,
                                     const google::protobuf::MessageLite &object) {
    if (!message.has_version()) {
        assert(!message.has_owner_soid());
        message.set_owner(m_steamId); // for old builds
        message.set_version(m_version);
        message.mutable_owner_soid()->set_type(SoIdTypeSteamId);
        message.mutable_owner_soid()->set_id(m_steamId);
    } else {
        assert(message.has_owner_soid());
    }

    CMsgSOMultipleObjects_SingleObject *single = message.add_objects_modified();
    single->set_type_id(type);
    single->set_object_data(object.SerializeAsString());
}

void Inventory::ToSingleObject(CMsgSOSingleObject &message, SOTypeId type,
                               const google::protobuf::MessageLite &object) {
    assert(!message.has_owner_soid());
    assert(!message.has_version());
    assert(!message.has_type_id());
    assert(!message.has_object_data());

    message.set_owner(m_steamId); // for old builds
    message.set_version(m_version);
    message.mutable_owner_soid()->set_type(SoIdTypeSteamId);
    message.mutable_owner_soid()->set_id(m_steamId);

    message.set_type_id(type);
    message.set_object_data(object.SerializeAsString());
}

uint32_t Inventory::AccountId() const {
    return m_steamId & 0xffffffff;
}

uint32_t Inventory::GetLowItemId(uint32_t lowItemId) {

    // This doesn't return until the item id is unique for this session, try with the provided
    // item id first, if it's invalid or already in use increment it

    if (!lowItemId) {
        m_lastLowItemId++;
        lowItemId = m_lastLowItemId;
    }

    for (;; lowItemId++) {
        if (!lowItemId) {
            // item ids should be strictly monotonically increasing, but
            // on overflow resume at the first nonzero ID
            m_lastLowItemId = 1;
            lowItemId = m_lastLowItemId;
        }

        if (m_items.count(ComposeItemId(AccountId(), lowItemId))) {
            // item id collision
            continue;
        }

        if (lowItemId > m_lastLowItemId) {
            m_lastLowItemId = lowItemId;
        }

        // ok
        return lowItemId;
    }
}

void Inventory::CreateItem(uint32_t lowId, const KeyValue &kv) {
    lowId = GetLowItemId(lowId);
    uint64_t itemId = ComposeItemId(AccountId(), lowId);

    // this will succeed, GetLowItemId confirmed there are no collisions
    [[maybe_unused]] auto [it, inserted] = m_items.try_emplace(itemId, lowId, AccountId(), kv, m_itemSchema);
    assert(inserted);
}

Item &Inventory::CreateItem(InventoryModify &modify, ItemDesc &&desc) {
    uint32_t lowId = GetLowItemId(0);
    uint64_t itemId = ComposeItemId(AccountId(), lowId);

    // this will succeed, GetLowItemId confirmed there are no collisions
    auto [it, inserted] = m_items.try_emplace(itemId, lowId, std::move(desc));
    assert(inserted);

    modify.MarkItemCreated(lowId);

    return it->second;
}

void Inventory::ReadFromFile() {
    std::error_code ec;
    const bool hasSavePath = !m_path.empty();
    const bool saved = hasSavePath && fs::exists(m_path, ec);
    // The same default item may be selected for more than one team.
    KeyValueRead inventoryRead{saved ? m_path : m_config.m_initialInventory, false};
    if (!inventoryRead.Good()) {
        // Preserve an unreadable save for manual recovery.
        m_canWrite = hasSavePath && !saved && !ec;
        if (hasSavePath && !m_canWrite)
            GBE_DIAG_ERROR("GC_CSGO", "Inventory unreadable, saving disabled");
        return;
    }
    m_canWrite = hasSavePath && !ec;

    const KeyValue &inventoryKey = inventoryRead.Root();
    size_t skipped = 0;

    auto version = inventoryKey.GetNumber<uint64_t>("version", 1);
    if (version && version < UINT64_MAX)
        m_version = version;
    const KeyValue *itemsKey = inventoryKey.GetSubkey("items");
    if (itemsKey) {
        m_items.reserve(itemsKey->Subkeys().size());

        for (const KeyValue &itemKey : itemsKey->Subkeys()) {
            if (!itemKey.GetNumber<uint32_t>("def_index")) {
                ++skipped;
                continue;
            }
            uint32_t lowItemId = FromString<uint32_t>(itemKey.Name());
            CreateItem(lowItemId, itemKey);
        }
    }

    const KeyValue *defaultEquipsKey = inventoryKey.GetSubkey("default_equips");
    if (defaultEquipsKey) {
        m_defaultEquips.reserve(defaultEquipsKey->Subkeys().size());

        for (const KeyValue &defaultEquipKey : defaultEquipsKey->Subkeys()) {
            uint32_t defIndex = FromString<uint32_t>(defaultEquipKey.Name());
            if (!defIndex) {
                ++skipped;
                continue;
            }
            uint32_t classId = defaultEquipKey.GetNumber<uint32_t>("class_id");
            uint32_t slotId = defaultEquipKey.GetNumber<uint32_t>("slot_id");
            auto existing = std::find_if(m_defaultEquips.begin(), m_defaultEquips.end(),
                                         [classId, slotId](const DefaultEquip &equip) {
                                             return equip.classId == classId && equip.slotId == slotId;
                                         });
            if (existing != m_defaultEquips.end())
                existing->defIndex = defIndex;
            else
                m_defaultEquips.emplace_back(defIndex, classId, slotId);
        }
    }

    // A valid KeyValues document can still contain unreadable records. Keep
    // the usable items in memory, but never replace a partially loaded save.
    if (skipped && saved) {
        m_canWrite = false;
        GBE_DIAG_ERROR("GC_CSGO", "Skipped %zu invalid inventory entries, saving disabled", skipped);
    }
}

// Merge only after the optional legacy import. Keep edits, duplicate copies,
// storage units and both teams' equipped slots exactly as the player left them.
void Inventory::GenerateCosmetics() {
    if (!m_config.m_autoInventory.enabled)
        return;
    auto cosmetics = m_itemSchema.TakeCosmetics();
    if (!m_canWrite && !m_path.empty())
        return;
    if (cosmetics.empty()) {
        GBE_DIAG_WARN("GC_CSGO", "Auto inventory: no matching cosmetics in item schema");
        return;
    }

    std::unordered_set<uint64_t> owned[2];
    std::unordered_set<uint32_t> positions;
    size_t existingUnits = 0;
    for (const auto &[id, item] : m_items) {
        auto def = item.DefIndex();
        if (def == ItemDefIndex::Casket)
            ++existingUnits;
        uint32_t kit = 0;
        if (def == ItemDefIndex::MusicKit) {
            kit = item.GetAttributeValue<uint32_t>(AttributeDefIndex::MusicId);
        } else if (def == ItemDefIndex::Sticker || def == ItemDefIndex::Patch ||
                   def == ItemDefIndex::Spray || def == ItemDefIndex::SprayPaint) {
            if (def == ItemDefIndex::SprayPaint)
                def = ItemDefIndex::Spray;
            kit = item.GetAttributeValue<uint32_t>(AttributeDefIndex::StickerId0);
        } else {
            kit = FloatToUint32(item.GetAttributeValue<float>(AttributeDefIndex::TexturePrefab));
        }
        owned[item.HasAttribute(AttributeDefIndex::KillEater)].insert(ItemToSetKey(def, kit));
        positions.insert(item.GetDesc().inventory);
    }

    const auto before = m_items.size();
    uint32_t position = 1;
    auto insert = [&](ItemDesc &&desc) {
        while (positions.count(position))
            ++position;
        desc.inventory = position++;
        const auto low = GetLowItemId(0);
        m_items.try_emplace(ComposeItemId(AccountId(), low), low, std::move(desc));
        return low;
    };

    // The Source 1 client can take minutes to process thousands of visible
    // stickers on login. Let it fetch these on demand via real storage units.
    std::vector<ItemDesc> stickers;
    for (const auto &[item, statTrak] : cosmetics) {
        if (owned[statTrak].count(ItemToSetKey(item.itemDefIndex, item.kitDefIndex)))
            continue;
        ItemDesc desc{};
        if (!m_itemSchema.ItemDescForLootListItem(item, statTrak, ItemOriginCrate, UnacknowledgedInvalid,
                                                  desc, &m_config.m_autoInventory))
            continue;
        if (m_config.m_autoInventory.storeStickers && desc.defIndex == ItemDefIndex::Sticker)
            stickers.push_back(std::move(desc));
        else
            insert(std::move(desc));
    }

    constexpr size_t batch = 500;
    ItemDesc storage{};
    size_t units = 0;
    if (stickers.size() > batch && m_itemSchema.GetItemDesc(ItemDefIndex::Casket, ItemOriginPurchased,
                                                            UnacknowledgedInvalid, storage)) {
        for (size_t first = 0; first < stickers.size(); first += batch) {
            const size_t end = std::min(first + batch, stickers.size());
            auto unit = storage;
            ++units;
            unit.attributes.emplace_back(AttributeDefIndex::CustomName, "Stickers " + std::to_string(existingUnits + units));
            unit.attributes.emplace_back(AttributeDefIndex::CasketItemsCount, static_cast<uint32_t>(end - first));
            unit.attributes.emplace_back(AttributeDefIndex::CasketModificationDate, static_cast<uint32_t>(time(nullptr)));
            const auto low = insert(std::move(unit));
            for (size_t i = first; i < end; ++i) {
                stickers[i].attributes.emplace_back(AttributeDefIndex::CasketIdLow, low);
                stickers[i].attributes.emplace_back(AttributeDefIndex::CasketIdHigh, HighItemIdFromAccountId(AccountId()));
            }
        }
    }
    for (auto &sticker : stickers)
        insert(std::move(sticker));

    if (m_items.size() != before)
        ++m_version;
    GBE_DIAG_INFO("GC_CSGO", "Auto inventory: %zu candidates, %zu added, %zu new storage units, %zu total",
                  cosmetics.size(), m_items.size() - before - units, units, m_items.size());
}

void Inventory::WriteToFile() const {
    if (!m_canWrite || m_path.empty())
        return;
    auto temporary = m_path;
    temporary += ".tmp";
    FILE *f = OpenFile(temporary, true);
    if (!f) {
        GBE_DIAG_ERROR("GC_CSGO", "Failed to open inventory for writing");
        return;
    }

    KeyValueWrite write{f};
    write.AddNumber("version", m_version);

    {
        write.BeginBlock("items");

        for (const auto &pair : m_items) {
            write.BeginBlock(std::to_string(pair.second.LowId()));
            pair.second.ToKeyValue(write);
            write.EndBlock();
        }

        write.EndBlock();
    }

    if (!m_defaultEquips.empty()) {
        write.BeginBlock("default_equips");

        for (const DefaultEquip &defaultEquip : m_defaultEquips) {
            write.BeginBlock(std::to_string(defaultEquip.defIndex));
            write.AddNumber("class_id", defaultEquip.classId);
            write.AddNumber("slot_id", defaultEquip.slotId);
            write.EndBlock();
        }

        write.EndBlock();
    }

    const bool failed = ferror(f) != 0;
    std::error_code ec;
    if (fclose(f) == 0 && !failed) {
        fs::rename(temporary, m_path, ec);
        if (!ec)
            return;
    }
    fs::remove(temporary, ec);
    GBE_DIAG_ERROR("GC_CSGO", "Failed to replace saved inventory");
}

void Inventory::BuildCacheSubscription(CMsgSOCacheSubscribed &message, int level, bool server) {
    if (!server) {
        m_clientCache.subscribed = true;
        m_clientCache.items.clear();
    }

    message.set_owner(m_steamId); // for old builds
    message.set_version(m_version);
    message.mutable_owner_soid()->set_type(SoIdTypeSteamId);
    message.mutable_owner_soid()->set_id(m_steamId);

    {
        CMsgSOCacheSubscribed_SubscribedType *object = message.add_objects();
        object->set_type_id(SOTypeItem);

        for (const auto &pair : m_items) {
            if (server && !pair.second.HasEquips()) {
                continue;
            }

            if (GetCasketId(pair.second)) {
                // don't add casketed items
                continue;
            }

            CSOEconItem serialized;
            pair.second.ToCSOEconItem(serialized, AccountId(), m_itemSchema, m_oldProtocol);
            object->add_object_data(serialized.SerializeAsString());
            if (!server)
                m_clientCache.items.insert(pair.first);
        }
    }

    {
        CSOPersonaDataPublic personaData;
        personaData.set_player_level(level);
        personaData.set_elevated_state(true);

        CMsgSOCacheSubscribed_SubscribedType *object = message.add_objects();
        object->set_type_id(SOTypePersonaDataPublic);
        object->add_object_data(personaData.SerializeAsString());
    }

    if (!server) {
        CSOEconGameAccountClient accountClient;
        // Report enough space for the visible cache, including after generation
        // is disabled on a previously expanded inventory.
        const auto visible = m_clientCache.items.size();
        constexpr size_t baseSlots = 1000;
        accountClient.set_additional_backpack_slots(visible > baseSlots ? static_cast<uint32_t>(visible) : 0);
        accountClient.set_bonus_xp_timestamp_refresh(static_cast<uint32_t>(time(nullptr)));
        accountClient.set_bonus_xp_usedflags(16);
        accountClient.set_elevated_state(ElevatedStatePrime);
        accountClient.set_elevated_timestamp(ElevatedStatePrime);

        CMsgSOCacheSubscribed_SubscribedType *object = message.add_objects();
        object->set_type_id(SOTypeGameAccountClient);
        object->add_object_data(accountClient.SerializeAsString());
    }

    {
        CMsgSOCacheSubscribed_SubscribedType *object = message.add_objects();
        object->set_type_id(SOTypeDefaultEquippedDefinitionInstanceClient);

        for (const DefaultEquip &defaultEquip : m_defaultEquips) {
            CSOEconDefaultEquippedDefinitionInstanceClient proto;
            DefaultEquipToProto(proto, defaultEquip, AccountId());
            object->add_object_data(proto.SerializeAsString());
        }
    }
}

InventoryChangeMessages Inventory::EquipItem(uint64_t itemId, uint32_t classId, uint32_t slotId) {
    InventoryModify modify;
    if (!EquipItem(modify, itemId, classId, slotId)) {
        return {};
    }

    return FinishChanges(modify);
}

bool Inventory::EquipItem(InventoryModify &modify, uint64_t itemId, uint32_t classId, uint32_t slotId) {
    if (slotId == SlotUnequip) {
        // unequipping a specific item from all slots
        return UnequipItem(modify, itemId);
    }

    if (itemId == UINT64_MAX)
        return false;

    if (!itemId) {
        // unequip from this slot, itemid not provided so nothing gets equipped
        UnequipItem(modify, classId, slotId);
        return true;
    }

    uint32_t defIndex, paintKitIndex;
    if (IsDefaultItemId(itemId, defIndex, paintKitIndex)) {
        if (!defIndex)
            return false;
        // if an item is equipped in this slot, unequip it first
        UnequipItem(modify, classId, slotId);

        DefaultEquip &defaultEquip = m_defaultEquips.emplace_back(defIndex, classId, slotId);
        modify.MarkDefaultEquipChanged(defaultEquip);

        return true;
    }

    Item *item = FindItem(itemId);
    if (!item || GetCasketId(*item)) {
        return false; // didn't modify anything
    }

    // if an item is equipped in this slot, unequip it first
    UnequipItem(modify, classId, slotId);

    modify.AddItemEquip(*item, classId, slotId);

    return true;
}

InventoryChangeMessages Inventory::RemoveItem(uint64_t itemId) {
    InventoryModify modify;
    if (!DestroyItemById(modify, itemId)) {
        return {};
    }

    return FinishChanges(modify);
}

InventoryChangeMessages Inventory::UseItem(uint64_t itemId) {
    InventoryModify modify;
    Item *item = FindItem(itemId);
    if (!item || GetCasketId(*item)) {
        return {};
    }

    if (item->DefIndex() != ItemDefIndex::Spray) {
        return {};
    }

    // create an unsealed spray based on the sealed one
    ItemDesc temp = item->GetDesc();
    temp.defIndex = ItemDefIndex::SprayPaint;
    Item &unsealed = CreateItem(modify, std::move(temp));
    uint64_t unsealedId = unsealed.FullIdFor(AccountId());

    // remove the sealed spray from our inventory
    DestroyItem(modify, item);

    // equip the new spray, this will also unequip the old one if we had one
    EquipItem(modify, unsealedId, 0, LoadoutSlotGraffiti);

    modify.SetItemAttribute(unsealed, AttributeDefIndex::SpraysRemaining, 50u);

    return FinishChanges(modify, k_EGCItemCustomizationNotification_GraffitiUnseal, {unsealedId});
}

InventoryChangeMessages Inventory::UnlockCrate(uint64_t crateId, uint64_t keyId) {
    Item *crate = FindItem(crateId);
    const Item *key = FindItem(keyId);
    if (!crate || GetCasketId(*crate) || keyId == crateId || (keyId && (!key || GetCasketId(*key))) ||
        !m_itemSchema.AcceptsKey(crate->DefIndex(), key ? key->DefIndex() : ItemDefIndex{})) {
        return {};
    }

    CaseOpening caseOpening{m_itemSchema};

    ItemDesc temp;
    if (!caseOpening.SelectItemFromCrate(crate->DefIndex(), temp)) {
        return {};
    }

    InventoryModify modify;
    Item &item = CreateItem(modify, std::move(temp));
    uint64_t itemId = item.FullIdFor(AccountId());

    if (m_config.m_destroyUsedItems) {
        DestroyItem(modify, crate);
        DestroyItemById(modify, keyId);
    }

    return FinishChanges(modify, k_EGCItemCustomizationNotification_UnlockCrate, {itemId});
}

InventoryChangeMessages Inventory::SetItemPositions(const CMsgSetItemPositions &message,
                                                    std::vector<CMsgItemAcknowledged> &acknowledgements) {
    for (const CMsgSetItemPositions_ItemPosition &position : message.item_positions()) {
        if (!position.has_position() || (!position.item_id() && !position.legacy_item_id()))
            return {};
        uint64_t itemId =
            position.has_item_id() ? position.item_id() : ComposeItemId(AccountId(), position.legacy_item_id());
        const Item *item = FindItem(itemId);
        if (!item || GetCasketId(*item)) {
            return {};
        }
    }

    InventoryModify modify;

    for (const CMsgSetItemPositions_ItemPosition &position : message.item_positions()) {
        uint64_t itemId =
            position.has_item_id() ? position.item_id() : ComposeItemId(AccountId(), position.legacy_item_id());
        Item *item = FindItem(itemId);

        CMsgItemAcknowledged &acknowledgement = acknowledgements.emplace_back();
        item->ToEconItemPreviewDataBlock(*acknowledgement.mutable_iteminfo(), AccountId());

        modify.SetItemInventory(*item, position.position());
    }

    return FinishChanges(modify);
}

static AttributeDefIndex StickerAttributeForSlot(AttributeDefIndex defIndex, uint32_t slot) {
    // offset by id, wear, scale, rotation
    uint32_t result = FromEnum(defIndex) + (slot * 4);
    return ToEnum<AttributeDefIndex>(result);
}

InventoryChangeMessages Inventory::ApplySticker(const CMsgApplySticker &message) {
    InventoryModify modify;

    assert(message.has_sticker_item_id());
    assert(message.has_sticker_slot());
    assert(!message.has_sticker_wear());

    Item *sticker = FindItem(message.sticker_item_id());
    if (!sticker || (sticker->DefIndex() != ItemDefIndex::Sticker && sticker->DefIndex() != ItemDefIndex::Patch) ||
        GetCasketId(*sticker) || message.sticker_item_id() == message.item_item_id()) {
        return {};
    }

    Item *item = nullptr;
    if (!message.baseitem_defidx()) {
        item = FindItem(message.item_item_id());
        if (!item || GetCasketId(*item)) {
            return {};
        }
    }

    // get the sticker kit def index
    uint32_t stickerKit = sticker->GetAttributeValue<uint32_t>(AttributeDefIndex::StickerId0);
    if (!stickerKit) {
        return {};
    }

    if (!item) {
        assert(message.baseitem_defidx() && !message.item_item_id());

        ItemDesc desc{};
        if (!m_itemSchema.GetItemDesc(ToEnum<ItemDefIndex>(message.baseitem_defidx()), ItemOriginBaseItem,
                                      UnacknowledgedInvalid, desc))
            return {};
        item = &CreateItem(modify, std::move(desc));
    } else {
        assert(!message.baseitem_defidx() && message.item_item_id());
    }

    auto attributeStickerId = StickerAttributeForSlot(AttributeDefIndex::StickerId0, message.sticker_slot());
    auto attributeStickerWear = StickerAttributeForSlot(AttributeDefIndex::StickerWear0, message.sticker_slot());

    // add the sticker id attribute
    modify.SetItemAttribute(*item, attributeStickerId, stickerKit);

    if (sticker->DefIndex() != ItemDefIndex::Patch) {
        modify.SetItemAttribute(*item, attributeStickerWear, 0.0f);
    }

    uint64_t itemId = item->FullIdFor(AccountId());

    if (m_config.m_destroyUsedItems) {
        DestroyItem(modify, sticker);
    }

    return FinishChanges(modify, k_EGCItemCustomizationNotification_ApplySticker, {itemId});
}

static void RemoveStickerAttributes(InventoryModify &modify, Item &item, uint32_t slot) {

    auto attributeStickerId = StickerAttributeForSlot(AttributeDefIndex::StickerId0, slot);
    auto attributeStickerWear = StickerAttributeForSlot(AttributeDefIndex::StickerWear0, slot);
    modify.RemoveItemAttributes(item, {attributeStickerId, attributeStickerWear});
}

static bool HasStickers(const Item &item) {
    for (uint32_t slot = 0; slot < MaxStickers; ++slot) {
        if (item.HasAttribute(StickerAttributeForSlot(AttributeDefIndex::StickerId0, slot)))
            return true;
    }
    return false;
}

InventoryChangeMessages Inventory::ScrapeSticker(const CMsgApplySticker &message) {
    InventoryModify modify;
    Item *item = FindItem(message.item_item_id());
    if (!item || GetCasketId(*item)) {
        return {};
    }

    if (!item->HasAttribute(StickerAttributeForSlot(AttributeDefIndex::StickerId0, message.sticker_slot())))
        return {};
    auto attributeStickerWear = StickerAttributeForSlot(AttributeDefIndex::StickerWear0, message.sticker_slot());

    float wearIncrement = 1.0f / 9;

    // Patches have no wear and are removed on the first scrape.
    auto wearUpdate = modify.IncrementItemAttribute(*item, attributeStickerWear, wearIncrement, 0.0f, 1.0f);
    if (wearUpdate != AttributeIncrement::Ok) {

        EGCItemCustomizationNotification request = k_EGCItemCustomizationNotification_RemoveSticker;
        if (wearUpdate == AttributeIncrement::NoAttribute) {
            request = k_EGCItemCustomizationNotification_RemovePatch;
        }

        RemoveStickerAttributes(modify, *item, message.sticker_slot());
        if (item->GetDesc().origin == ItemOriginBaseItem && !HasStickers(*item) &&
            !item->HasAttribute(AttributeDefIndex::CustomName)) {
            // this was a default weapon clone with a sticker so destroy the entire item
            uint64_t fakeItemId = static_cast<uint64_t>(item->DefIndex()) | ItemIdDefaultItemMask;
            DestroyItem(modify, item);
            return FinishChanges(modify, request, {fakeItemId});
        }

        return FinishChanges(modify, request, {item->FullIdFor(AccountId())});
    }

    return FinishChanges(modify);
}

InventoryChangeMessages Inventory::IncrementKillCountAttribute(uint64_t itemId, uint32_t amount) {
    Item *item = FindItem(itemId);
    if (!item) {
        return {};
    }

    InventoryModify modify;
    modify.IncrementItemAttribute(*item, AttributeDefIndex::KillEater, static_cast<int>(amount));
    return FinishChanges(modify);
}

InventoryChangeMessages Inventory::NameItem(uint64_t nameTagId, uint64_t itemId, std::string_view name) {
    InventoryModify modify;
    Item *item = FindItem(itemId);
    if (!item || GetCasketId(*item)) {
        return {};
    }

    const Item *tag = FindItem(nameTagId);
    if (itemId == nameTagId ||
        (nameTagId && (!tag || tag->DefIndex() != ItemDefIndex::NameTag || GetCasketId(*tag))))
        return {};
    modify.SetItemAttribute(*item, AttributeDefIndex::CustomName, std::string{name});

    // caskets get updated here...
    if (item->DefIndex() == ItemDefIndex::Casket) {
        if (!item->HasAttribute(AttributeDefIndex::CasketItemsCount)) {
            modify.SetItemAttribute(*item, AttributeDefIndex::CasketItemsCount, 0u);
        }

        uint32_t modifyTime = static_cast<uint32_t>(time(nullptr));
        modify.SetItemAttribute(*item, AttributeDefIndex::CasketModificationDate, modifyTime);
    }

    if (m_config.m_destroyUsedItems) {
        assert(nameTagId != itemId);
        DestroyItemById(modify, nameTagId);
    }

    return FinishChanges(modify, k_EGCItemCustomizationNotification_NameItem, {itemId});
}

InventoryChangeMessages Inventory::NameBaseItem(uint64_t nameTagId, uint32_t defIndex, std::string_view name) {
    const Item *tag = FindItem(nameTagId);
    if (nameTagId && (!tag || tag->DefIndex() != ItemDefIndex::NameTag || GetCasketId(*tag)))
        return {};
    InventoryModify modify;

    ItemDesc desc{};
    if (!m_itemSchema.GetItemDesc(ToEnum<ItemDefIndex>(defIndex), ItemOriginBaseItem, UnacknowledgedInvalid, desc))
        return {};

    Item &item = CreateItem(modify, std::move(desc));
    uint64_t itemId = item.FullIdFor(AccountId());

    modify.SetItemAttribute(item, AttributeDefIndex::CustomName, std::string{name});

    if (m_config.m_destroyUsedItems) {
        assert(nameTagId != itemId);
        DestroyItemById(modify, nameTagId);
    }

    return FinishChanges(modify, k_EGCItemCustomizationNotification_NameBaseItem, {itemId});
}

InventoryChangeMessages Inventory::RemoveItemName(uint64_t itemId) {
    InventoryModify modify;
    Item *item = FindItem(itemId);
    if (!item || GetCasketId(*item) || !item->HasAttribute(AttributeDefIndex::CustomName)) {
        return {};
    }

    if (item->GetDesc().origin == ItemOriginBaseItem && !HasStickers(*item)) {
        uint64_t fakeItemId = static_cast<uint64_t>(item->DefIndex()) | ItemIdDefaultItemMask;
        DestroyItem(modify, item);
        return FinishChanges(modify, k_EGCItemCustomizationNotification_RemoveItemName, {fakeItemId});
    }

    modify.RemoveItemAttributes(*item, {AttributeDefIndex::CustomName});

    return FinishChanges(modify, k_EGCItemCustomizationNotification_RemoveItemName,
                         {item->FullIdFor(AccountId())});
}

Item *Inventory::FindItem(uint64_t itemId) {
    auto it = m_items.find(itemId);
    if (it != m_items.end()) {
        return &it->second;
    }

    return nullptr;
}

static void EmbedStorageReference(InventoryModify &modify, Item &item, uint64_t storageId) {
    uint32_t low = (storageId & UINT32_MAX);
    modify.SetItemAttribute(item, AttributeDefIndex::CasketIdLow, low);

    uint32_t high = (storageId >> 32) & UINT32_MAX;
    modify.SetItemAttribute(item, AttributeDefIndex::CasketIdHigh, high);

    modify.RemoveItemEquips(item);
}

InventoryChangeMessages Inventory::LoadCasketContents(uint64_t casketId) {
    if (!m_clientCache.subscribed) {
        return {};
    }

    InventoryChangeMessages messages;

    for (const auto &[itemId, item] : m_items) {
        if (m_clientCache.items.count(itemId) || GetCasketId(item) != casketId) {
            continue;
        }

        CSOEconItem econItem;
        item.ToCSOEconItem(econItem, AccountId(), m_itemSchema, m_oldProtocol);
        ToSingleObject(messages.client.created.emplace_back(), SOTypeItem, econItem);
        m_clientCache.items.insert(itemId);
    }

    return messages;
}

InventoryChangeMessages Inventory::CasketItemAdd(uint64_t casketId, uint64_t itemId) {
    InventoryModify modify;
    Item *storage = FindItem(casketId);
    if (!storage) {
        return {};
    }

    Item *target = FindItem(itemId);
    if (!target) {
        return {};
    }

    if (storage->DefIndex() != ItemDefIndex::Casket || target->DefIndex() == ItemDefIndex::Casket ||
        GetCasketId(*target)) {
        return {};
    }

    auto result = modify.IncrementItemAttribute(*storage, AttributeDefIndex::CasketItemsCount, 1, 1000);
    if (result == AttributeIncrement::OutOfRange) {
        return FinishChanges(modify, k_EGCItemCustomizationNotification_CasketTooFull, {casketId});
    }

    if (result != AttributeIncrement::Ok) {
        return {};
    }

    uint32_t modifyTime = static_cast<uint32_t>(time(nullptr));
    modify.SetItemAttribute(*storage, AttributeDefIndex::CasketModificationDate, modifyTime);

    EmbedStorageReference(modify, *target, casketId);

    return FinishChanges(modify, k_EGCItemCustomizationNotification_CasketAdded, {casketId});
}

InventoryChangeMessages Inventory::CasketItemExtract(uint64_t casketId, uint64_t itemId) {
    InventoryModify modify;
    Item *storage = FindItem(casketId);
    if (!storage) {
        return {};
    }

    Item *target = FindItem(itemId);
    if (!target) {
        return {};
    }

    if (storage->DefIndex() != ItemDefIndex::Casket || GetCasketId(*target) != casketId) {
        return {};
    }

    auto result = modify.IncrementItemAttribute(*storage, AttributeDefIndex::CasketItemsCount, -1, 1000);
    if (result != AttributeIncrement::Ok) {
        return {};
    }

    uint32_t modifyTime = static_cast<uint32_t>(time(nullptr));
    modify.SetItemAttribute(*storage, AttributeDefIndex::CasketModificationDate, modifyTime);

    modify.RemoveItemAttributes(*target, {AttributeDefIndex::CasketIdLow, AttributeDefIndex::CasketIdHigh});

    return FinishChanges(modify, k_EGCItemCustomizationNotification_CasketRemoved, {casketId});
}

constexpr size_t CraftInputItemCount = 10;

static bool SelectCraftOutputItem(const Item *(&inputItems)[CraftInputItemCount], const ItemSchema &itemSchema,
                                  ItemDesc &outputDesc) {
    std::vector<const LootListItem *> choices;
    auto rarity = inputItems[0]->GetRarity();
    if (rarity < Rarity::Common || rarity >= Rarity::Ancient)
        return false;
    for (const auto *item : inputItems) {
        // Older saves may have assigned Common to every imported finish.
        const auto [set, schemaRarity] = itemSchema.FindPaintedItem(
            item->DefIndex(), item->GetAttributeValue<float>(AttributeDefIndex::TexturePrefab));
        if (!set || schemaRarity != rarity || item->GetRarity() != rarity ||
            item->HasAttribute(AttributeDefIndex::KillEater) !=
                inputItems[0]->HasAttribute(AttributeDefIndex::KillEater))
            return false;
        const size_t beforeCount = choices.size();
        for (const auto &candidate : set->items)
            if (FromEnum(candidate.rarity) == FromEnum(rarity) + 1 && candidate.rarity <= Rarity::Ancient)
                choices.push_back(&candidate);
        if (choices.size() == beforeCount)
            return false;
    }
    if (choices.empty())
        return false;
    const auto *selected = Random::Select(choices);

    // GetCraftOutput will set the wear as lerp(minWear, maxWear, averageWear)
    float averageWear = 0.0f;

    for (const Item *item : inputItems) {
        averageWear += item->GetAttributeValue<float>(AttributeDefIndex::TextureWear);
    }

    averageWear /= CraftInputItemCount;

    bool statTrak = inputItems[0]->HasAttribute(AttributeDefIndex::KillEater);

    return itemSchema.GetCraftOutput(*selected, averageWear, statTrak, outputDesc);
}

InventoryChangeMessages Inventory::CraftItem(const std::vector<uint64_t> &inputItemIds, uint64_t &outputItemId) {
    if (inputItemIds.size() != CraftInputItemCount ||
        std::unordered_set<uint64_t>(inputItemIds.begin(), inputItemIds.end()).size() != CraftInputItemCount) {
        return {};
    }

    const Item *inputItems[CraftInputItemCount]{};
    for (size_t i = 0; i < CraftInputItemCount; i++) {
        inputItems[i] = FindItem(inputItemIds[i]);
        if (!inputItems[i] || GetCasketId(*inputItems[i])) {
            return {};
        }
    }

    ItemDesc outputDesc;
    if (!SelectCraftOutputItem(inputItems, m_itemSchema, outputDesc)) {
        return {};
    }

    InventoryModify modify;

    Item &outputItem = CreateItem(modify, std::move(outputDesc));
    outputItemId = outputItem.FullIdFor(AccountId());

    if (m_config.m_destroyUsedItems) {
        for (uint64_t id : inputItemIds) {
            DestroyItemById(modify, id);
        }
    }

    return FinishChanges(modify);
}

bool Inventory::UnequipItem(InventoryModify &modify, uint64_t itemId) {
    uint32_t defIndex, paintKitIndex;
    if (IsDefaultItemId(itemId, defIndex, paintKitIndex)) {
        // not supported
        return false;
    }

    Item *item = FindItem(itemId);
    if (!item) {
        return false;
    }

    modify.RemoveItemEquips(*item);

    return true;
}

void Inventory::UnequipItem(InventoryModify &modify, uint32_t classId, uint32_t slotId) {
    // check non default items first
    for (auto &pair : m_items) {
        modify.RemoveItemEquip(pair.second, classId, slotId);
    }

    // check default equips, just delete the references locally
    auto predicate = [classId, slotId](const DefaultEquip &equip) {
        return equip.classId == classId && equip.slotId == slotId;
    };

    std::copy_if(m_defaultEquips.begin(), m_defaultEquips.end(), std::back_inserter(modify.m_removedDefaults),
                 predicate);
    EraseIf(m_defaultEquips, predicate);
}

bool Inventory::DestroyItemById(InventoryModify &modify, uint64_t itemId) {
    auto it = m_items.find(itemId);
    if (it == m_items.end()) {
        return false;
    }

    Item &item = it->second;

    Item *casket = FindItem(GetCasketId(item));
    if (casket && casket->DefIndex() == ItemDefIndex::Casket) {
        modify.IncrementItemAttribute(*casket, AttributeDefIndex::CasketItemsCount, -1);
        modify.SetItemAttribute(*casket, AttributeDefIndex::CasketModificationDate,
                                static_cast<uint32_t>(time(nullptr)));
    }

    if (item.DefIndex() == ItemDefIndex::Casket) {
        for (auto &pair : m_items) {
            if (GetCasketId(pair.second) == itemId) {
                modify.RemoveItemAttributes(pair.second,
                                            {AttributeDefIndex::CasketIdLow, AttributeDefIndex::CasketIdHigh});
            }
        }
    }

    m_items.erase(it);

    modify.MarkItemDestroyed(static_cast<uint32_t>(itemId));
    return true;
}

void Inventory::DestroyItem(InventoryModify &modify, Item *item) {
    DestroyItemById(modify, item->FullIdFor(AccountId()));
}

} // namespace gbe::csgo
