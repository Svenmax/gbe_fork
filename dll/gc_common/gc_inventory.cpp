/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "gc_common/gc_inventory.h"
#include "gc_common/gc_msg_headers.h"
#include "gc_common/gc_wire_envelope.h"
#include "dll/local_storage.h"
#include "dll/settings.h"
#include "diag/gbe_diag_log.h"

namespace gbe::gc {
namespace {
constexpr auto items_user_file = "items.json";
uint64 item_id_local_to_network(uint64 item_id, Settings &settings)
{
    if (item_id == 0)
        return 0;

    uint32 account_id = settings.get_local_steam_id().GetAccountID();

    if (settings.use_32bit_inventory_item_ids) {
        item_id <<= 20ull;
        item_id |= static_cast<uint64>(account_id) & 0x000FFFFFull;
    } else {
        item_id <<= 32ull;
        item_id |= static_cast<uint64>(account_id);
    }

    return item_id;
}

uint64 item_id_network_to_local(uint64 item_id, Settings &settings)
{
    if (settings.use_32bit_inventory_item_ids) {
        item_id >>= 20ull;
    } else {
        item_id >>= 32ull;
    }

    return item_id;
}

} // namespace

const std::vector<Econ_Item> &Inventory::Load(Local_Storage &storage, Settings &settings, bool dota)
{
    if (items_loaded)
        return items;

    items_loaded = true;

    nlohmann::json items_json;
    if (!storage.load_json_file("", items_user_file, items_json) || !items_json.is_object())
        return items;

    const char *env_unlock_disable = std::getenv("GBE_DOTA_UNLOCK_ITEMS");
    const bool dota_vpk_unlock_enabled =
        dota &&
        !(env_unlock_disable && std::strcmp(env_unlock_disable, "0") == 0);
    size_t skipped_untouched_vpk_items = 0;

    for (auto it = items_json.begin(); it != items_json.end(); it++) {
        Econ_Item new_item{};
        try {
            new_item.id = std::stoull(it.key());
        } catch (...) {
            continue;
        }
        if (new_item.id == 0)
            continue;

        try {
            new_item.def = it->value("definition", 0u);
            new_item.level = it->value("level", 1u);
            new_item.quality = static_cast<EItemQuality>(it->value("quality", 0));
            new_item.inv_pos = it->value("inventory_pos", 0u);
            new_item.quantity = it->value("quantity", 1u);
            new_item.flags = it->value("flags", 0u);
            new_item.origin = it->value("origin", 0u);
            new_item.custom_name = it->value("custom_name", std::string());
            new_item.custom_desc = it->value("custom_desc", std::string());
            new_item.original_id = it->value("original_id", 0ull);
            new_item.style = it->value("style", 0u);
            new_item.in_use = false;

            if (it->contains("equip_states")) {
                for (const auto &equip : it->at("equip_states")) {
                    uint32 class_id = equip.value("class", 0u);
                    uint32 slot_id = equip.value("slot", 0u);
                    new_item.equip_states.insert({ class_id, slot_id });
                }
            }

            if (it->contains("attributes")) {
                for (const auto &attr : it->at("attributes")) {
                    Econ_Item_Attribute new_attr{};
                    new_attr.def = attr.value("definition", 0u);
                    if (new_attr.def == 0)
                        continue;

                    if (attr.contains("value")) {
                        new_attr.type = Econ_Item_Attribute::ATTR_TYPE_DEFAULT;
                        float value = attr.value("value", 0.0f);
                        ser_var<float>(new_attr.value_bytes, value);
                        new_attr.value = value;
                    } else if (attr.contains("value_float")) {
                        new_attr.type = Econ_Item_Attribute::ATTR_TYPE_FLOAT;
                        float value = attr.value("value_float", 0.0f);
                        ser_var<float>(new_attr.value_bytes, value);
                        new_attr.value = value;
                    } else if (attr.contains("value_int")) {
                        new_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
                        uint32 value = attr.value("value_int", 0u);
                        ser_var<uint32>(new_attr.value_bytes, value);
                        memcpy(&new_attr.value, &value, sizeof(float));
                    } else if (attr.contains("value_string")) {
                        new_attr.type = Econ_Item_Attribute::ATTR_TYPE_STRING;
                        std::string value = attr.value("value_string", std::string());
                        new_attr.value_bytes = value + '\0';
                        new_attr.value = 0.0f;
                    } else if (attr.contains("value_bytes_hex")) {
                        new_attr.type = Econ_Item_Attribute::ATTR_TYPE_STRING;
                        std::string hex = attr.value("value_bytes_hex", std::string());
                        if (!gbe::gc::DecodeHexString(hex.c_str(), new_attr.value_bytes))
                            continue;
                        new_attr.value = 0.0f;
                    } else {
                        continue;
                    }

                    new_item.attributes.push_back(new_attr);
                }
            }
        } catch (std::exception &e) {
            const char *errorMessage = e.what();
            PRINT_DEBUG("error parsing item %llu: %s", new_item.id, errorMessage);
            continue;
        }

        const uint64 raw_local_id = new_item.id;
        new_item.id = item_id_local_to_network(new_item.id, settings);
        new_item.original_id = item_id_local_to_network(new_item.original_id, settings);

        if (!check_econ_item_name(new_item.custom_name)) {
            new_item.custom_name.clear();
        }

        if (!check_econ_item_desc(new_item.custom_desc)) {
            new_item.custom_desc.clear();
        }

        if (dota && is_dota_vpk_auto_local_item_id(raw_local_id)) {
            new_item.vpk_auto_injected = true;
            if (dota_vpk_unlock_enabled && !has_user_item_customizations(new_item)) {
                ++skipped_untouched_vpk_items;
                continue;
            }
        }

        items.push_back(new_item);
    }

    if (skipped_untouched_vpk_items > 0) {
        GBE_DIAG_INST(gbe::diag::Level::Debug, "GC", this,
            "GC_DOTA_ITEMS",
            "pruned %zu untouched legacy VPK items while loading items.json (kept %zu user/customized items)",
            skipped_untouched_vpk_items,
            items.size());
    }

    return items;
}

void Inventory::Save(Local_Storage &storage, Settings &settings) const
{
    nlohmann::json items_json = nlohmann::json::object();

    for (const Econ_Item &item : items) {
        if (!should_persist_econ_item(item))
            continue;

        uint64 item_id = item_id_network_to_local(item.id, settings);

        nlohmann::json json_item;
        json_item["definition"] = item.def;
        json_item["level"] = item.level;
        json_item["quality"] = item.quality;
        json_item["inventory_pos"] = item.inv_pos;
        json_item["quantity"] = item.quantity;
        json_item["flags"] = item.flags;
        json_item["origin"] = item.origin;
        json_item["custom_name"] = item.custom_name;
        json_item["custom_desc"] = item.custom_desc;
        json_item["original_id"] = item_id_network_to_local(item.original_id, settings);
        json_item["style"] = item.style;

        for (auto &[class_id, slot_id] : item.equip_states) {
            nlohmann::json json_equip;
            json_equip["class"] = class_id;
            json_equip["slot"] = slot_id;
            json_item["equip_states"].push_back(json_equip);
        }

        for (const Econ_Item_Attribute &attr : item.attributes) {
            nlohmann::json json_attr;
            json_attr["definition"] = attr.def;

            switch (attr.type) {
                case Econ_Item_Attribute::ATTR_TYPE_DEFAULT: {
                    float value;
                    attr.value_bytes.copy(reinterpret_cast<char *>(&value), sizeof(float));
                    json_attr["value"] = value;
                    break;
                }
                case Econ_Item_Attribute::ATTR_TYPE_FLOAT: {
                    float value;
                    attr.value_bytes.copy(reinterpret_cast<char *>(&value), sizeof(float));
                    json_attr["value_float"] = value;
                    break;
                }
                case Econ_Item_Attribute::ATTR_TYPE_INT: {
                    uint32 value;
                    attr.value_bytes.copy(reinterpret_cast<char *>(&value), sizeof(uint32));
                    json_attr["value_int"] = value;
                    break;
                }
                case Econ_Item_Attribute::ATTR_TYPE_STRING: {
                    const bool has_trailing_nul = !attr.value_bytes.empty() && attr.value_bytes.back() == '\0';
                    const size_t text_size = has_trailing_nul ? attr.value_bytes.size() - 1u : attr.value_bytes.size();
                    bool printable_text = true;
                    for (size_t i = 0; i < text_size; ++i) {
                        const unsigned char ch = static_cast<unsigned char>(attr.value_bytes[i]);
                        if (ch == 0 || !std::isprint(ch)) {
                            printable_text = false;
                            break;
                        }
                    }

                    if (printable_text) {
                        json_attr["value_string"] = attr.value_bytes.substr(0, text_size);
                    } else {
                        json_attr["value_bytes_hex"] = gbe::gc::FormatHex(reinterpret_cast<const uint8 *>(attr.value_bytes.data()), attr.value_bytes.size());
                    }
                    break;
                }
            }

            json_item["attributes"].push_back(json_attr);
        }

        items_json[std::to_string(item_id)] = json_item;
    }

    storage.write_json_file("", items_user_file, items_json);
}

void Inventory::Track(CSteamID user, SteamAPICall_t call, bool is_gc)
{
    requests_.push_back({std::chrono::steady_clock::now(), user, call, is_gc});
}

SteamAPICall_t Inventory::Find(CSteamID user) const
{
    for (const auto &request : requests_)
        if (request.steam_id == user)
            return request.steam_api_call;
    return k_uAPICallInvalid;
}

bool Inventory::Complete(CSteamID user, SteamAPICall_t call)
{
    const auto it = std::find_if(requests_.begin(), requests_.end(), [&](const auto &request) {
        return request.steam_id == user && request.steam_api_call == call;
    });
    if (it == requests_.end())
        return false;
    requests_.erase(it);
    return true;
}

void Inventory::Remove(CSteamID user)
{
    remote_.erase(user);
    requests_.erase(std::remove_if(requests_.begin(), requests_.end(), [&](const auto &request) {
        return request.steam_id == user;
    }), requests_.end());
}

std::vector<Inventory::Request> Inventory::Expire()
{
    const auto cutoff = std::chrono::steady_clock::now() - std::chrono::seconds(7);
    const auto end = std::find_if(requests_.begin(), requests_.end(), [&](const auto &request) {
        return request.created >= cutoff;
    });
    std::vector<Request> expired(requests_.begin(), end);
    requests_.erase(requests_.begin(), end);
    return expired;
}

void Inventory::Reset()
{
    items_loaded = false;
    items.clear();
    remote_.clear();
    requests_.clear();
}

} // namespace gbe::gc
