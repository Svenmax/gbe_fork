// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_session.h"
#include "dll/steam_game_coordinator.h"
#include <utf8.h>

namespace gbe::csgo {

// Read the former GBE items.json through the common loader. Only subsequent
// mutations write the new per-account KeyValues save. Leave the source intact.
void Inventory::ImportLegacy(const std::vector<Econ_Item> &items, bool compactIds) {
    for (const auto &old : items) {
        if (!old.def)
            continue;
        auto low = GetLowItemId(static_cast<uint32_t>(old.id >> (compactIds ? 20 : 32)));
        ItemDesc item{};
        item.defIndex = ToEnum<ItemDefIndex>(old.def);
        item.inventory = old.inv_pos;
        item.quality = static_cast<Quality>(old.quality);
        item.level = old.level;
        item.flags = old.flags;
        item.origin = old.origin;
        item.rarity = Rarity::Common;
        for (const auto &[team, slot] : old.equip_states)
            item.equips.emplace_back(team, slot);
        for (const auto &attr : old.attributes) {
            auto def = ToEnum<AttributeDefIndex>(attr.def);
            auto type = m_itemSchema.GetAttributeType(def);
            if (type == AttributeType::String) {
                auto text = attr.value_bytes;
                if (!text.empty() && text.back() == 0)
                    text.pop_back();
                item.attributes.emplace_back(def, std::move(text));
            } else if (attr.value_bytes.size() == 4) {
                if (type == AttributeType::Uint32) {
                    uint32_t value;
                    std::memcpy(&value, attr.value_bytes.data(), sizeof(value));
                    if (attr.type == Econ_Item_Attribute::ATTR_TYPE_DEFAULT && attr.value >= 0 &&
                        attr.value < 4294967296.0)
                        value = static_cast<uint32_t>(attr.value);
                    item.attributes.emplace_back(def, value);
                } else {
                    float value;
                    std::memcpy(&value, attr.value_bytes.data(), sizeof(value));
                    item.attributes.emplace_back(def, value);
                    if (def == AttributeDefIndex::TexturePrefab) {
                        const auto [set, rarity] = m_itemSchema.FindPaintedItem(item.defIndex, value);
                        if (set)
                            item.rarity = rarity;
                    }
                }
            }
        }
        if (!old.custom_name.empty()) {
            const bool hasCustomName = std::any_of(item.attributes.begin(), item.attributes.end(),
                                                   [](const ItemAttribute &attribute) {
                                                       return attribute.DefIndex() == AttributeDefIndex::CustomName;
                                                   });
            if (!hasCustomName)
                item.attributes.emplace_back(AttributeDefIndex::CustomName, old.custom_name);
        }
        m_items.try_emplace(ComposeItemId(AccountId(), low), low, std::move(item));
    }
}

namespace {
// The classic StructMsgHeader omits the message type (supplied by SendMessage).
class Reader {
    std::string_view bytes;

  public:
    Reader(const void *data, size_t size) : bytes(static_cast<const char *>(data), size) {}
    template <typename T> bool Read(T &value) {
        if (bytes.size() < sizeof(value))
            return false;
        std::memcpy(&value, bytes.data(), sizeof(value));
        bytes.remove_prefix(sizeof(value));
        return true;
    }
    bool Name(std::string_view &value) {
        uint8_t sentinel;
        if (!Read(sentinel))
            return false;
        auto end = bytes.find('\0');
        if (end == std::string_view::npos || end == 0 || end > 128)
            return false;
        value = bytes.substr(0, end);
        return utf8::is_valid(value.begin(), value.end()) && value.find_first_of("\r\n") == std::string_view::npos;
    }
};
} // namespace

void CsgoGcCoordinator::Impl::HandleLegacy(uint32_t type, const void *data, uint32_t size) {
    Reader reader(data, size);
    uint16_t version;
    uint64_t target, source;
    if (!reader.Read(version) || version != 1 || !reader.Read(target) || target != gc::kJobIdNil ||
        !reader.Read(source))
        return;
    delivery = gc::GcDeliveryContext::Direct(app, id);
    uint64_t item, tool;
    std::string_view name;
    switch (type) {
    case k_EMsgGCDelete:
        if (reader.Read(item))
            Publish(inventory->RemoveItem(item));
        break;
    case k_EMsgGCNameItem:
        if (reader.Read(tool) && reader.Read(item) && reader.Name(name))
            Publish(inventory->NameItem(tool, item, name));
        break;
    case k_EMsgGCNameBaseItem: {
        uint32_t definition;
        if (reader.Read(tool) && reader.Read(definition) && reader.Name(name))
            Publish(inventory->NameBaseItem(tool, definition, name));
        break;
    }
    case k_EMsgGCRemoveItemName:
        if (reader.Read(item))
            Publish(inventory->RemoveItemName(item));
        break;
    case k_EMsgGCUnlockCrate: {
        if (!reader.Read(tool) || !reader.Read(item))
            return;
        auto result = inventory->UnlockCrate(item, tool);
        if (!result.changed)
            return;
        Publish(result);
        // Early builds also expect a separate empty protobuf response.
        Packet request;
        request.delivery = delivery;
        request.has_source_job = source != gc::kJobIdNil;
        request.source_job_id = source;
        Send(k_EMsgGCUnlockCrateResponse, CMsgRequestInventoryRefresh{}, &request);
        break;
    }
    case k_EMsgGCCraft: {
        uint16_t recipe, count;
        if (!reader.Read(recipe) || !reader.Read(count) || count != 10)
            return;
        std::vector<uint64_t> input(count);
        for (auto &id : input)
            if (!reader.Read(id))
                return;
        uint64_t output = 0;
        auto result = inventory->CraftItem(input, output);
        if (!output)
            return;
        Publish(result);
        std::string response("\x01\0", 2);
        gc::AppendFixed64LE(response, source);
        gc::AppendFixed64LE(response, gc::kJobIdNil);
        response.append(6, '\0');
        response.append("\x01\0", 2);
        gc::AppendFixed64LE(response, output);
        host.push_incoming_immediate(k_EMsgGCCraftResponse, response);
        break;
    }
    default:
        break;
    }
}

} // namespace gbe::csgo
