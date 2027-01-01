// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_item_schema.h"
#include "diag/gbe_diag_log.h"
#include "csgo_case_opening.h"
#include "csgo_config.h"
#include "csgo_item.h"
#include "csgo_keyvalue.h"
#include "csgo_random.h"

namespace gbe::csgo {

// ideally this would get parsed from the item schema...
static Rarity ItemRarityFromString(std::string_view name) {
    const std::pair<std::string_view, Rarity> rarityNames[] = {
        {"default", Rarity::Default}, {"common", Rarity::Common},     {"uncommon", Rarity::Uncommon},
        {"rare", Rarity::Rare},       {"mythical", Rarity::Mythical}, {"legendary", Rarity::Legendary},
        {"ancient", Rarity::Ancient}, {"immortal", Rarity::Immortal}, {"unusual", Rarity::Unusual},
    };

    for (const auto &pair : rarityNames) {
        if (pair.first == name) {
            return pair.second;
        }
    }

    return Rarity::Common;
}

// ideally this would get parsed from the item schema...
static Quality ItemQualityFromString(std::string_view name) {
    const std::pair<std::string_view, Quality> qualityNames[] = {
        {"normal", Quality::Normal},         {"genuine", Quality::Genuine},
        {"vintage", Quality::Vintage},       {"unusual", Quality::Unusual},
        {"unique", Quality::Unique},         {"community", Quality::Community},
        {"developer", Quality::Developer},   {"selfmade", Quality::Selfmade},
        {"customized", Quality::Customized}, {"strange", Quality::Strange},
        {"completed", Quality::Completed},   {"haunted", Quality::Haunted},
        {"tournament", Quality::Tournament},
    };

    for (const auto &pair : qualityNames) {
        if (pair.first == name) {
            return pair.second;
        }
    }

    return Quality::Unique;
}

static std::optional<AttributeType> AttributeTypeFromKeyValue(const KeyValue &key) {
    std::string_view type = key.GetString("attribute_type");
    if (type.size()) {
        if (type == "float") {
            return AttributeType::Float;
        } else if (type == "uint32") {
            return AttributeType::Uint32;
        } else if (type == "string") {
            return AttributeType::String;
        } else {
            // not supported, fall back to float
            return std::nullopt;
        }
    }

    bool integer = key.GetNumber<int>("stored_as_integer");
    return integer ? AttributeType::Uint32 : AttributeType::Float;
}

ItemInfo::ItemInfo(ItemDefIndex defIndex)
    : m_defIndex{defIndex}, m_rarity{Rarity::Common}, m_quality{Quality::Normal}, m_level{1}, m_isCoupon{false},
      m_willProduceStatTrak{false} {
    // RecursiveParseItem parses the rest
}

PaintKitInfo::PaintKitInfo(const KeyValue &key, float fallbackMinFloat, float fallbackMaxFloat)
    : m_defIndex{FromString<uint32_t>(key.Name())},
      m_rarity{Rarity::Common} // rarity is not set here, done in ParsePaintKitRarities
{
    m_minFloat = key.GetNumber<float>("wear_remap_min", fallbackMinFloat);
    m_maxFloat = key.GetNumber<float>("wear_remap_max", fallbackMaxFloat);
    m_minFloat = std::clamp(m_minFloat, 0.0f, 1.0f);
    m_maxFloat = std::clamp(m_maxFloat, m_minFloat, 1.0f);
}

StickerKitInfo::StickerKitInfo(const KeyValue &key)
    : m_defIndex{FromString<uint32_t>(key.Name())}, m_rarity{Rarity::Common} {
    std::string_view rarity = key.GetString("item_rarity");
    if (rarity.size()) {
        m_rarity = ItemRarityFromString(rarity);
    }
}

MusicDefinitionInfo::MusicDefinitionInfo(const KeyValue &key) : m_defIndex{FromString<uint32_t>(key.Name())} {
}

Rarity LootListItem::CaseRarity() const {
    if (quality == Quality::Unusual) {
        return Rarity::Unusual;
    }

    return rarity;
}

ItemSchema::ItemSchema(const GCConfig &config) : config(config) {
    // items_extra.txt augments the game's public schema, but is optional.
    std::error_code ec;
    const bool hasExtra = fs::is_regular_file(config.m_extraSchemaPath, ec) && !ec;
    std::optional<KeyValueRead> itemSchemaRead;
    if (hasExtra) {
        itemSchemaRead.emplace(config.m_extraSchemaPath);
        if (!itemSchemaRead->Good() || !itemSchemaRead->MergeToFromFile(config.m_itemSchemaPath)) {
            // A failed merge can leave a partially modified tree. Reparse the base in a fresh reader.
            GBE_DIAG_WARN("GC_CSGO", "Failed to load combined item schema, retrying without items_extra.txt");
            itemSchemaRead.emplace(config.m_itemSchemaPath);
        }
    } else {
        itemSchemaRead.emplace(config.m_itemSchemaPath);
    }
    if (!itemSchemaRead->Good()) {
        GBE_DIAG_WARN("GC_CSGO", "Item definitions unavailable, using built-in attribute types");
        return;
    }

    const KeyValue &itemSchema = itemSchemaRead->Root();

    const KeyValue *itemsGame = itemSchema.GetSubkey("items_game");
    if (!itemsGame) {
        return;
    }

    const KeyValue *attributesKey = itemsGame->GetSubkey("attributes");
    if (attributesKey) {
        ParseAttributes(attributesKey);
    }

    const KeyValue *itemsKey = itemsGame->GetSubkey("items");
    if (itemsKey) {
        ParseItems(itemsKey, itemsGame->GetSubkey("prefabs"));
    }

    const KeyValue *stickerKitsKey = itemsGame->GetSubkey("sticker_kits");
    if (stickerKitsKey) {
        ParseStickerKits(stickerKitsKey);
    }

    const KeyValue *paintKitsKey = itemsGame->GetSubkey("paint_kits");
    if (paintKitsKey) {
        ParsePaintKits(paintKitsKey);
    }

    const KeyValue *paintKitsRarityKey = itemsGame->GetSubkey("paint_kits_rarity");
    if (paintKitsRarityKey) {
        ParsePaintKitRarities(paintKitsRarityKey);
    }

    const KeyValue *musicDefinitionsKey = itemsGame->GetSubkey("music_definitions");
    if (musicDefinitionsKey) {
        ParseMusicDefinitions(musicDefinitionsKey);
    }

    const KeyValue *lootListsKey = itemsGame->GetSubkey("client_loot_lists");
    if (lootListsKey) {
        ParseLootLists(lootListsKey);
    }

    const KeyValue *revolvingLootListsKey = itemsGame->GetSubkey("revolving_loot_lists");
    if (revolvingLootListsKey) {
        ParseRevolvingLootLists(revolvingLootListsKey);
    }

    const KeyValue *itemSetsKey = itemsGame->GetSubkey("item_sets");
    if (itemSetsKey) {
        ParseItemSets(itemSetsKey);
    }
    if (config.m_autoInventory.enabled)
        ParseCosmetics(*itemsGame);
}

AttributeType ItemSchema::GetAttributeType(AttributeDefIndex defIndex) const {
    auto it = m_attributeTypes.find(defIndex);
    if (it == m_attributeTypes.end()) {
        // Common static attributes also work without an installed game schema.
        using A = AttributeDefIndex;
        if (defIndex == A::CustomName)
            return AttributeType::String;
        const auto id = FromEnum(defIndex);
        if ((id >= 113 && id <= 136 && (id - 113) % 4 == 0) || (id >= 270 && id <= 273) ||
            defIndex == A::KillEater || defIndex == A::KillEaterScoreType || defIndex == A::SpraysRemaining ||
            defIndex == A::SprayTintId || defIndex == A::MusicId || defIndex == A::QuestId ||
            defIndex == A::AlternateIcon)
            return AttributeType::Uint32;
        return AttributeType::Float;
    }

    return it->second;
}

template <typename T> static auto GetAttributeInfo(T &itemInfo, AttributeDefIndex defIndex) {
    for (auto &attribute : itemInfo.m_attributes) {
        if (attribute.defIndex == defIndex) {
            return &attribute;
        }
    }

    return static_cast<decltype(itemInfo.m_attributes.data())>(nullptr);
}

static uint32_t SupplyCrateSeriesFromItemInfo(const ItemInfo &info) {
    const ItemAttributeInfo *attribute = GetAttributeInfo(info, AttributeDefIndex::SupplyCrateSeries);
    if (!attribute) {
        return 0;
    }

    // this can be either a float or an int
    if (std::holds_alternative<float>(attribute->value)) {
        return FloatToUint32(std::get<float>(attribute->value));
    } else if (std::holds_alternative<uint32_t>(attribute->value)) {
        return std::get<uint32_t>(attribute->value);
    }

    return 0;
}

bool ItemSchema::AcceptsKey(ItemDefIndex crate, ItemDefIndex key) const {
    const auto found = m_itemInfo.find(crate);
    if (found == m_itemInfo.end())
        return false;
    const auto &associated = found->second.m_associatedItems;
    if (!associated.empty())
        return std::find(associated.begin(), associated.end(), key) != associated.end();
    // Keyless containers do not have an associated_items entry. Some older
    // schemas identify keys solely by their tool type.
    if (FromEnum(key) == 0)
        return true;
    const auto tool = m_itemInfo.find(key);
    return tool != m_itemInfo.end() && tool->second.m_isKey;
}

const LootList *ItemSchema::GetCrateLootList(ItemDefIndex crateDefIndex) const {
    auto itemSearch = m_itemInfo.find(crateDefIndex);
    if (itemSearch == m_itemInfo.end()) {
        return nullptr;
    }

    uint32_t supplyCrateSeries = SupplyCrateSeriesFromItemInfo(itemSearch->second);
    if (!supplyCrateSeries) {
        return nullptr;
    }

    auto lootListSearch = m_revolvingLootLists.find(supplyCrateSeries);
    if (lootListSearch == m_revolvingLootLists.end()) {
        return nullptr;
    }

    return &lootListSearch->second;
}

uint32_t ItemSchema::GetCrateSupplyCrateSeries(ItemDefIndex crateDefIndex) const {
    auto itemSearch = m_itemInfo.find(crateDefIndex);
    if (itemSearch == m_itemInfo.end()) {
        return 0;
    }

    return SupplyCrateSeriesFromItemInfo(itemSearch->second);
}

bool ItemSchema::ItemDescForLootListItem(const LootListItem &lootListItem, bool statTrak, ItemOrigin origin,
                                         UnacknowledgedType unacknowledgedType, ItemDesc &desc,
                                         const AutoInventoryConfig *preset) const {
    // A coupon resolves to a concrete reward. Never follow a coupon cycle.
    auto target = m_itemInfo.find(lootListItem.itemDefIndex);
    if (target == m_itemInfo.end() || target->second.m_isCoupon ||
        !GetItemDesc(lootListItem.itemDefIndex, origin, unacknowledgedType, desc)) {
        return false;
    }

    // quality override, stattrak makes it strange if it's not an unusual
    if (statTrak && lootListItem.quality != Quality::Unusual) {
        desc.quality = Quality::Strange;
    } else {
        desc.quality = lootListItem.quality;
    }

    // rarity override
    if (lootListItem.rarity < Rarity::Common || lootListItem.rarity > Rarity::Immortal)
        return false;
    desc.rarity = lootListItem.rarity;

    if (lootListItem.type == LootListItemSticker || lootListItem.type == LootListItemPatch) {

        desc.attributes.emplace_back(AttributeDefIndex::StickerId0, lootListItem.kitDefIndex);
    } else if (lootListItem.type == LootListItemSpray) {
        desc.attributes.emplace_back(AttributeDefIndex::StickerId0, lootListItem.kitDefIndex);

        const auto tint = preset ? FromEnum(GraffitiTint::Min)
                                 : Random::Uint32(FromEnum(GraffitiTint::Min), FromEnum(GraffitiTint::Max));
        desc.attributes.emplace_back(AttributeDefIndex::SprayTintId, tint);
    } else if (lootListItem.type == LootListItemMusicKit) {
        desc.attributes.emplace_back(AttributeDefIndex::MusicId, lootListItem.kitDefIndex);
    } else if (lootListItem.type == LootListItemPaintable) {
        desc.attributes.emplace_back(AttributeDefIndex::TexturePrefab,
                                     static_cast<float>(lootListItem.kitDefIndex));

        const auto seed = preset ? preset->seed : Random::Uint32(0, 1000);
        const auto wear = preset ? std::clamp(preset->wear, lootListItem.minFloat, lootListItem.maxFloat)
                                 : Random::Float(lootListItem.minFloat, lootListItem.maxFloat);
        desc.attributes.emplace_back(AttributeDefIndex::TextureSeed, static_cast<float>(seed));
        desc.attributes.emplace_back(AttributeDefIndex::TextureWear, wear);
    }

    if (statTrak) {
        const bool plainKnife = preset && lootListItem.type == LootListItemNoAttribute &&
                                target->second.m_cosmetic == CosmeticKind::Knife;
        if (!plainKnife && lootListItem.type != LootListItemMusicKit && lootListItem.type != LootListItemPaintable)
            return false;

        desc.attributes.emplace_back(AttributeDefIndex::KillEater, 0u);

        uint32_t scoreType = (lootListItem.type == LootListItemMusicKit) ? 1 : 0;
        desc.attributes.emplace_back(AttributeDefIndex::KillEaterScoreType, scoreType);
    }

    return true;
}

std::pair<const ItemSet *, Rarity> ItemSchema::FindPaintedItem(ItemDefIndex item, float paintKit) const {
    const auto kit = FloatToUint32(paintKit);
    if (!kit || static_cast<float>(kit) != paintKit)
        return {};
    auto it = m_itemToSet.find(ItemToSetKey(item, kit));
    if (it == m_itemToSet.end())
        return {};
    const auto &[index, rarity] = it->second;
    return {&m_itemSets[index], rarity};
}

bool ItemSchema::GetCraftOutput(const LootListItem &item, float wear, bool statTrak, ItemDesc &desc) const {
    if (!GetItemDesc(item.itemDefIndex, ItemOriginCrafted, UnacknowledgedCrafted, desc)) {
        return false;
    }

    // quality override, stattrak makes it strange if it's not an unusual
    if (statTrak && item.quality != Quality::Unusual) {
        desc.quality = Quality::Strange;
    } else {
        desc.quality = item.quality;
    }

    // rarity override
    if (item.rarity < Rarity::Common || item.rarity > Rarity::Immortal)
        return false;
    desc.rarity = item.rarity;

    if (item.type != LootListItemPaintable)
        return false;

    desc.attributes.emplace_back(AttributeDefIndex::TexturePrefab, static_cast<float>(item.kitDefIndex));

    desc.attributes.emplace_back(AttributeDefIndex::TextureSeed, static_cast<float>(Random::Uint32(0, 1000)));

    desc.attributes.emplace_back(AttributeDefIndex::TextureWear,
                                 item.minFloat + (item.maxFloat - item.minFloat) * wear);

    if (statTrak) {
        desc.attributes.emplace_back(AttributeDefIndex::KillEater, 0u);

        desc.attributes.emplace_back(AttributeDefIndex::KillEaterScoreType, 0u);
    }

    return true;
}

bool ItemSchema::GetItemDesc(ItemDefIndex defIndex, ItemOrigin origin, UnacknowledgedType unacknowledgedType,
                             ItemDesc &desc) const {
    auto itemSearch = m_itemInfo.find(defIndex);
    if (itemSearch == m_itemInfo.end()) {
        return false;
    }

    const ItemInfo &itemInfo = itemSearch->second;

    if (itemInfo.m_isCoupon) {

        auto lootListSearch = m_lootLists.find(std::string{itemInfo.m_lootListName});
        if (lootListSearch == m_lootLists.end()) {
            return false;
        }

        const LootList &lootList = lootListSearch->second;
        if (!lootList.subLists.empty() || lootList.items.size() != 1)
            return false;
        if (lootList.items.front().itemDefIndex == defIndex)
            return false;

        const LootListItem &lootListItem = lootList.items.front();

        bool statTrak = itemInfo.m_willProduceStatTrak &&
                        (lootListItem.type == LootListItemMusicKit || lootListItem.type == LootListItemPaintable);

        return ItemDescForLootListItem(lootListItem, statTrak, origin, unacknowledgedType, desc);
    }

    desc.inventory = InventoryUnacknowledged(unacknowledgedType);
    desc.defIndex = defIndex;
    desc.level = itemInfo.m_level;
    desc.quality = itemInfo.m_quality;
    desc.flags = 0;
    desc.origin = origin;
    desc.inUse = false;
    desc.rarity = itemInfo.m_rarity;

    return true;
}

void ItemSchema::ParseItems(const KeyValue *itemsKey, const KeyValue *prefabsKey) {
    m_itemInfo.reserve(itemsKey->Subkeys().size());

    for (const KeyValue &itemKey : itemsKey->Subkeys()) {
        if (itemKey.Name() == "default") {
            // ignore this
            continue;
        }

        ItemDefIndex defIndex = ToEnum<ItemDefIndex>(FromString<uint32_t>(itemKey.Name()));
        auto emplace = m_itemInfo.try_emplace(defIndex, defIndex);

        ParseItemRecursive(emplace.first->second, itemKey, prefabsKey);
    }
}

static std::vector<std::string_view> SplitString(std::string_view input, char delimiter) {
    size_t offset = 0;
    std::vector<std::string_view> result;

    while (true) {
        size_t i = input.find(delimiter, offset);
        if (i == std::string_view::npos) {
            result.emplace_back(input.substr(offset));
            break;
        }

        result.emplace_back(input.substr(offset, i - offset));
        offset = i + 1;
    }

    return result;
}

void ItemSchema::ParseItemRecursive(ItemInfo &info, const KeyValue &itemKey, const KeyValue *prefabsKey,
                                    unsigned depth) {
    if (depth > 32)
        return;
    std::string_view prefabString = itemKey.GetString("prefab");
    if (prefabString.size()) {
        // might have multiple specifications in a single statement
        std::vector<std::string_view> prefabNames = SplitString(prefabString, ' ');
        for (std::string_view prefabName : prefabNames) {
            if (prefabName == "melee_unusual")
                info.m_cosmetic = CosmeticKind::Knife;
            else if (prefabName == "hands_paintable")
                info.m_cosmetic = CosmeticKind::Gloves;
            else if (prefabName == "customplayertradable")
                info.m_cosmetic = CosmeticKind::Agent;
            else if (prefabName == "commodity_pin")
                info.m_cosmetic = CosmeticKind::Pin;
            const KeyValue *prefabKey = prefabsKey ? prefabsKey->GetSubkey(prefabName) : nullptr;
            if (prefabKey) {
                ParseItemRecursive(info, *prefabKey, prefabsKey, depth + 1);
            }
        }
    }

    std::string_view name = itemKey.GetString("name");
    if (name.size()) {
        info.m_name = name;
    }

    const auto *tool = itemKey.GetSubkey("tool");
    if (itemKey.GetString("item_class") == "weapon_case_key" || (tool && tool->GetString("type") == "decoder"))
        info.m_isKey = true;
    if (const auto *associated = itemKey.GetSubkey("associated_items")) {
        for (const auto &entry : associated->Subkeys()) {
            auto id = FromString<uint32_t>(entry.Name());
            if (id)
                info.m_associatedItems.push_back(ToEnum<ItemDefIndex>(id));
        }
    }

    std::string_view quality = itemKey.GetString("item_quality");
    if (quality.size()) {
        info.m_quality = ItemQualityFromString(quality);
    }

    std::string_view rarity = itemKey.GetString("item_rarity");
    if (rarity.size()) {
        info.m_rarity = ItemRarityFromString(rarity);
    }

    uint32_t minLevel = itemKey.GetNumber<uint32_t>("min_ilevel", 0);
    uint32_t maxLevel = itemKey.GetNumber<uint32_t>("max_ilevel", 0);
    if (minLevel && maxLevel) {

        info.m_level = minLevel;
    }

    std::string_view itemType = itemKey.GetString("item_type");
    if (itemType.size()) {
        info.m_isCoupon = (itemType == "coupon");
    }

    std::string_view lootListName = itemKey.GetString("loot_list_name");
    if (lootListName.size()) {
        info.m_lootListName = lootListName;
    }

    info.m_willProduceStatTrak = itemKey.GetNumber("will_produce_stattrak", info.m_willProduceStatTrak);

    const KeyValue *attributes = itemKey.GetSubkey("attributes");
    if (attributes) {
        info.m_attributes.reserve(attributes->Subkeys().size());

        for (const KeyValue &attributeKey : attributes->Subkeys()) {
            ParseItemAttribute(info, attributeKey);
        }
    }
}

void ItemSchema::ParseItemAttribute(ItemInfo &itemInfo, const KeyValue &attributeKey) {
    auto it = m_attributeDefIndexes.find(std::string{attributeKey.Name()});
    if (it == m_attributeDefIndexes.end()) {
        // can't resolve def index, ignore
        return;
    }

    ItemAttributeInfo *attribute = GetAttributeInfo(itemInfo, it->second);
    if (!attribute) {
        attribute = &itemInfo.m_attributes.emplace_back();
        attribute->defIndex = it->second;
    }

    // 2 representations...
    std::string_view valueString;
    if (attributeKey.Subkeys().size()) {
        valueString = attributeKey.GetString("value");
    } else {
        valueString = attributeKey.String();
    }

    if (valueString.size()) {
        switch (GetAttributeType(attribute->defIndex)) {
        case AttributeType::Float:
            attribute->value = FromString<float>(valueString);
            break;

        case AttributeType::Uint32:
            attribute->value = FromString<uint32_t>(valueString);
            break;

        case AttributeType::String:
            attribute->value = std::string{valueString};
            break;
        }
    }
}

void ItemSchema::ParseAttributes(const KeyValue *attributesKey) {
    m_attributeTypes.reserve(attributesKey->Subkeys().size());
    m_attributeDefIndexes.reserve(attributesKey->Subkeys().size());

    for (const KeyValue &attributeKey : attributesKey->Subkeys()) {
        uint32_t defIndex = FromString<uint32_t>(attributeKey.Name());
        if (!defIndex)
            continue;

        std::optional<AttributeType> type = AttributeTypeFromKeyValue(attributeKey);
        if (!type.has_value()) {
            // unknown type, logged by AttributeTypeFromKeyValue
            continue;
        }

        m_attributeTypes.try_emplace(ToEnum<AttributeDefIndex>(defIndex), *type);

        m_attributeDefIndexes.try_emplace(std::string{attributeKey.GetString("name")},
                                          ToEnum<AttributeDefIndex>(defIndex));
    }
}

void ItemSchema::ParseStickerKits(const KeyValue *stickerKitsKey) {
    m_stickerKitInfo.reserve(stickerKitsKey->Subkeys().size());

    for (const KeyValue &stickerKitKey : stickerKitsKey->Subkeys()) {
        std::string_view name = stickerKitKey.GetString("name");

        m_stickerKitInfo.emplace(std::piecewise_construct, std::forward_as_tuple(name),
                                 std::forward_as_tuple(stickerKitKey));
    }
}

void ItemSchema::ParsePaintKits(const KeyValue *paintKitsKey) {
    m_paintKitInfo.reserve(paintKitsKey->Subkeys().size());

    const PaintKitInfo *defaultKit = nullptr;

    for (const KeyValue &paintKitKey : paintKitsKey->Subkeys()) {
        std::string_view name = paintKitKey.GetString("name");

        // fallback values in case either one is not specified
        float minFloat = defaultKit ? defaultKit->m_minFloat : 0.0f;
        float maxFloat = defaultKit ? defaultKit->m_maxFloat : 1.0f;

        auto [it, inserted] = m_paintKitInfo.emplace(std::piecewise_construct, std::forward_as_tuple(name),
                                                     std::forward_as_tuple(paintKitKey, minFloat, maxFloat));

        if (!defaultKit && inserted && it->second.m_defIndex == 0) {
            defaultKit = &it->second;
        }
    }
}

void ItemSchema::ParsePaintKitRarities(const KeyValue *raritiesKey) {
    for (const KeyValue &key : raritiesKey->Subkeys()) {
        PaintKitInfo *paintKitInfo = PaintKitInfoByName(key.Name());
        if (!paintKitInfo) {

            continue;
        }

        paintKitInfo->m_rarity = ItemRarityFromString(key.String());
    }
}

void ItemSchema::ParseMusicDefinitions(const KeyValue *musicDefinitionsKey) {
    m_musicDefinitionInfo.reserve(musicDefinitionsKey->Subkeys().size());

    for (const KeyValue &musicDefinitionKey : musicDefinitionsKey->Subkeys()) {
        std::string_view name = musicDefinitionKey.GetString("name");

        m_musicDefinitionInfo.emplace(std::piecewise_construct, std::forward_as_tuple(name),
                                      std::forward_as_tuple(musicDefinitionKey));
    }
}

static void ParseAttributeAndItemName(std::string_view input, std::string_view &attribute,
                                      std::string_view &item) {

    attribute = {};
    item = input;

    if (input.empty() || input[0] != '[')
        return;

    size_t attribEnd = input.find(']', 1);
    if (attribEnd == std::string_view::npos) {
        return;
    }

    attribute = input.substr(1, attribEnd - 1);
    item = input.substr(attribEnd + 1);
}

static LootListItemType LootListItemTypeFromName(std::string_view name, std::string_view attributeName) {
    if (attributeName.empty()) {
        return LootListItemNoAttribute;
    }

    const std::pair<std::string_view, LootListItemType> mapNames[] = {{"sticker", LootListItemSticker},
                                                                      {"spray", LootListItemSpray},
                                                                      {"patch", LootListItemPatch},
                                                                      {"musickit", LootListItemMusicKit}};

    for (const auto &pair : mapNames) {
        if (pair.first == name) {
            return pair.second;
        }
    }

    return LootListItemPaintable;
}

void ItemSchema::ParseLootLists(const KeyValue *lootListsKey) {
    m_lootLists.reserve(m_lootLists.size() + lootListsKey->Subkeys().size());

    for (const KeyValue &lootListKey : lootListsKey->Subkeys()) {
        LootList lootList{};
        bool isMissingEntries = false;

        // Upstream loot tables conventionally name rare special lists "unusual".
        bool unusual = (lootListKey.Name().find("unusual") != std::string_view::npos);
        lootList.isUnusual = unusual;

        for (const KeyValue &entryKey : lootListKey.Subkeys()) {
            std::string_view entryName = entryKey.Name();

            // check for options that we ignore
            if (entryName == "contains_patches_representing_organizations" ||
                entryName == "contains_stickers_autographed_by_proplayers" ||
                entryName == "contains_stickers_representing_organizations" ||
                entryName == "limit_description_to_number_rnd" || entryName == "public_list_contents" ||
                entryName == "attribute_templates") {
                continue;
            }

            if (entryName == "will_produce_stattrak") {
                lootList.willProduceStatTrak = true;
                continue;
            }

            if (entryName == "all_entries_as_additional_drops") {
                lootList.allEntriesAsAdditionalDrops = true;
                continue;
            }

            // check if it's another loot list
            auto listSearch = m_lootLists.find(std::string{entryKey.Name()});
            if (listSearch != m_lootLists.end()) {
                lootList.subLists.push_back(&listSearch->second);
                continue;
            }

            // check for an item
            LootListItem item;
            if (ParseLootListItem(item, entryName, unusual)) {
                lootList.items.push_back(item);
            } else {
                // this is expected to happen when using the new
                // items_extra.txt with an old game and items_game.txt
                isMissingEntries = true;
            }
        }

        if (isMissingEntries) {
            continue;
        }

        [[maybe_unused]] auto [it, inserted] =
            m_lootLists.try_emplace(std::string{lootListKey.Name()}, std::move(lootList));
        assert(inserted);
    }
}

static Rarity PaintedItemRarity(Rarity itemRarity, Rarity paintKitRarity) {
    int rarityValue = (static_cast<int>(itemRarity) - 1) + static_cast<int>(paintKitRarity);
    if (rarityValue < 0) {
        return Rarity::Default;
    }

    Rarity rarity = static_cast<Rarity>(rarityValue);
    if (rarity > Rarity::Ancient) {
        if (paintKitRarity == Rarity::Immortal) {
            return Rarity::Immortal;
        }

        return Rarity::Ancient;
    }

    return rarity;
}

// A paint kit is not valid on every paintable item. Source 1 encodes the
// definition, paint kit and wear icon in bits 16+, 2..15 and 0..1 respectively.
void ItemSchema::ParseCosmetics(const KeyValue &game) {
    const auto &options = config.m_autoInventory;
    std::unordered_set<uint64_t> seen;
    auto add = [&](LootListItem item, bool canTrack = false) {
        if (!FromEnum(item.itemDefIndex) || !seen.insert(ItemToSetKey(item.itemDefIndex, item.kitDefIndex)).second)
            return;
        m_cosmetics.push_back({item, false});
        if (canTrack && options.statTrak)
            m_cosmetics.push_back({item, true});
    };

    for (const auto &[def, info] : m_itemInfo) {
        const auto kind = info.m_cosmetic;
        if ((kind == CosmeticKind::Knife && options.knives) || (kind == CosmeticKind::Agent && options.agents) ||
            (kind == CosmeticKind::Pin && options.pins)) {
            LootListItem item;
            item.itemDefIndex = def;
            item.rarity = info.m_rarity;
            item.quality = kind == CosmeticKind::Knife ? Quality::Unusual : info.m_quality;
            add(item, kind == CosmeticKind::Knife);
        }
    }

    auto addPaint = [&](LootListItem item) {
        const auto &info = m_itemInfo.at(item.itemDefIndex);
        const bool knife = info.m_cosmetic == CosmeticKind::Knife;
        const bool gloves = info.m_cosmetic == CosmeticKind::Gloves;
        if ((knife && !options.knives) || (gloves && !options.gloves) ||
            (!knife && !gloves && !options.weapons))
            return;
        if (knife || gloves)
            item.quality = Quality::Unusual;
        add(item, !gloves);
    };
    const auto *icons = game.GetSubkey("alternate_icons2");
    const auto *weapons = icons ? icons->GetSubkey("weapon_icons") : nullptr;
    if (weapons && !weapons->Subkeys().empty()) {
        std::unordered_map<uint32_t, const PaintKitInfo *> paints;
        for (const auto &[name, kit] : m_paintKitInfo)
            if (!name.empty() && name != "workshop_default" && kit.m_defIndex)
                paints.emplace(kit.m_defIndex, &kit);

        for (const auto &icon : weapons->Subkeys()) {
            const uint32_t key = FromString<uint32_t>(icon.Name());
            const auto def = ToEnum<ItemDefIndex>(key >> 16);
            const auto found = m_itemInfo.find(def);
            const auto paint = paints.find((key >> 2) & 0x3fff);
            if (found == m_itemInfo.end() || paint == paints.end() || icon.GetString("icon_path").empty())
                continue;
            const auto &info = found->second;
            const auto &kit = *paint->second;
            LootListItem item;
            item.itemDefIndex = def;
            item.type = LootListItemPaintable;
            item.kitDefIndex = kit.m_defIndex;
            item.minFloat = kit.m_minFloat;
            item.maxFloat = kit.m_maxFloat;
            item.rarity = PaintedItemRarity(info.m_rarity, kit.m_rarity);
            item.quality = info.m_quality;
            addPaint(item);
        }
    } else {
        // Some older and reduced schemas only describe pairs in collections.
        for (const auto &set : m_itemSets)
            for (const auto &item : set.items)
                if (item.kitDefIndex)
                    addPaint(item);
    }

    if (const auto *stickers = game.GetSubkey("sticker_kits")) {
        for (const auto &kit : stickers->Subkeys()) {
            const auto name = kit.GetString("name");
            const auto index = FromString<uint32_t>(kit.Name());
            if (!index || name.empty())
                continue;
            LootListItem item;
            if (!kit.GetString("patch_material").empty()) {
                if (!options.patches)
                    continue;
                item.itemDefIndex = ItemDefIndex::Patch;
                item.type = LootListItemPatch;
            } else if (!kit.GetString("sticker_material").empty()) {
                const bool spray = name.substr(0, 6) == "spray_" ||
                                   (name.size() >= 9 && name.substr(name.size() - 9) == "_graffiti");
                if (spray ? !options.graffiti : !options.stickers)
                    continue;
                item.itemDefIndex = spray ? ItemDefIndex::Spray : ItemDefIndex::Sticker;
                item.type = spray ? LootListItemSpray : LootListItemSticker;
            } else {
                continue;
            }
            item.kitDefIndex = index;
            item.rarity = ItemRarityFromString(kit.GetString("item_rarity"));
            item.quality = Quality::Unique;
            add(item);
        }
    }

    const auto music = m_itemInfo.find(ItemDefIndex::MusicKit);
    if (options.music && music != m_itemInfo.end()) {
        for (const auto &[name, kit] : m_musicDefinitionInfo) {
            if (name.empty() || !kit.m_defIndex || name.substr(0, 6) == "valve_")
                continue;
            LootListItem item;
            item.itemDefIndex = ItemDefIndex::MusicKit;
            item.type = LootListItemMusicKit;
            item.kitDefIndex = kit.m_defIndex;
            item.rarity = music->second.m_rarity;
            item.quality = Quality::Unique;
            add(item, true);
        }
    }

    // Stable allocation across platforms, even before the first personal save.
    std::sort(m_cosmetics.begin(), m_cosmetics.end(), [](const Cosmetic &a, const Cosmetic &b) {
        const auto ak = ItemToSetKey(a.item.itemDefIndex, a.item.kitDefIndex);
        const auto bk = ItemToSetKey(b.item.itemDefIndex, b.item.kitDefIndex);
        return ak != bk ? ak < bk : a.statTrak < b.statTrak;
    });
}

bool ItemSchema::ParseLootListItem(LootListItem &item, std::string_view name, bool isUnusual) {
    // check for an attribute + item combo
    if (name.empty())
        return false;
    std::string_view attributeName, itemName;
    ParseAttributeAndItemName(name, attributeName, itemName);

    const ItemInfo *itemInfo = ItemInfoByName(itemName);
    if (!itemInfo) {
        return false;
    }

    item.itemDefIndex = itemInfo->m_defIndex;
    item.type = LootListItemTypeFromName(itemName, attributeName);

    // until proven otherwise...
    item.rarity = itemInfo->m_rarity;
    item.quality = isUnusual ? Quality::Unusual : itemInfo->m_quality;

    if (item.type == LootListItemNoAttribute) {
        // no attribute
    } else if (item.type == LootListItemSticker || item.type == LootListItemSpray ||
               item.type == LootListItemPatch) {
        // the attribute is the sticker name
        StickerKitInfo *stickerKitInfo = StickerKitInfoByName(attributeName);
        if (!stickerKitInfo) {
            return false;
        }

        item.kitDefIndex = stickerKitInfo->m_defIndex;

        // pretty sure this is literally the same as PaintedItemRarity
        item.rarity = PaintedItemRarity(itemInfo->m_rarity, stickerKitInfo->m_rarity);
    } else if (item.type == LootListItemMusicKit) {
        // the attribute is the music definition name
        MusicDefinitionInfo *musicDefinitionInfo = MusicDefinitionInfoByName(attributeName);
        if (!musicDefinitionInfo) {
            return false;
        }

        item.kitDefIndex = musicDefinitionInfo->m_defIndex;
    } else {
        // probably a paint kit
        if (item.type != LootListItemPaintable)
            return false;
        PaintKitInfo *paintKitInfo = PaintKitInfoByName(attributeName);
        if (!paintKitInfo) {
            return false;
        }

        item.kitDefIndex = paintKitInfo->m_defIndex;
        item.minFloat = paintKitInfo->m_minFloat;
        item.maxFloat = paintKitInfo->m_maxFloat;

        // paint kits affect the item rarity
        item.rarity = PaintedItemRarity(itemInfo->m_rarity, paintKitInfo->m_rarity);
    }

    return true;
}

void ItemSchema::ParseRevolvingLootLists(const KeyValue *revolvingLootListsKey) {
    m_revolvingLootLists.reserve(revolvingLootListsKey->Subkeys().size());

    for (const KeyValue &revolvingLootListKey : revolvingLootListsKey->Subkeys()) {
        uint32_t index;
        std::string_view lootListName;

        if (FromString<uint32_t>(revolvingLootListKey.Name(), index)) {
            // ok, name stores index and string stores name
            lootListName = revolvingLootListKey.String();
        } else {
            // otherwise assume name stores name and string stores index...
            index = FromString<uint32_t>(revolvingLootListKey.String());
            lootListName = revolvingLootListKey.Name();
        }

        if (!index || lootListName.empty())
            continue;

        auto it = m_lootLists.find(std::string{lootListName});
        if (it == m_lootLists.end()) {
            continue;
        }

        m_revolvingLootLists.try_emplace(index, it->second);
    }
}

void ItemSchema::ParseItemSets(const KeyValue *itemSetsKey) {
    m_itemSets.reserve(itemSetsKey->Subkeys().size());

    for (const KeyValue &setKv : itemSetsKey->Subkeys()) {
        const KeyValue *itemsKv = setKv.GetSubkey("items");
        if (!itemsKv) {
            continue;
        }

        if (setKv.GetString("is_collection", "1") != "1")
            continue;

        ItemSet itemSet{};
        itemSet.items.reserve(itemsKv->Subkeys().size());

        size_t setIndex = m_itemSets.size();

        for (const KeyValue &itemKv : itemsKv->Subkeys()) {
            LootListItem item;
            if (!ParseLootListItem(item, itemKv.Name(), false) || item.type != LootListItemPaintable) {
                continue;
            }

            uint64_t key = ItemToSetKey(item.itemDefIndex, item.kitDefIndex);

            m_itemToSet.try_emplace(key, setIndex, item.rarity);

            itemSet.items.push_back(item);
        }

        m_itemSets.push_back(std::move(itemSet));
    }
}

ItemInfo *ItemSchema::ItemInfoByName(std::string_view name) {
    for (auto &pair : m_itemInfo) {
        const ItemInfo &info = pair.second;
        if (info.m_name == name) {
            return &pair.second;
        }
    }

    return nullptr;
}

StickerKitInfo *ItemSchema::StickerKitInfoByName(std::string_view name) {
    auto it = m_stickerKitInfo.find(std::string{name});
    if (it == m_stickerKitInfo.end()) {
        return nullptr;
    }

    return &it->second;
}

PaintKitInfo *ItemSchema::PaintKitInfoByName(std::string_view name) {
    auto it = m_paintKitInfo.find(std::string{name});
    if (it == m_paintKitInfo.end()) {

        return nullptr;
    }

    return &it->second;
}

MusicDefinitionInfo *ItemSchema::MusicDefinitionInfoByName(std::string_view name) {
    auto it = m_musicDefinitionInfo.find(std::string{name});
    if (it == m_musicDefinitionInfo.end()) {
        return nullptr;
    }

    return &it->second;
}

} // namespace gbe::csgo
