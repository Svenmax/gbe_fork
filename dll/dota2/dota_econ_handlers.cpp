/* Dota 2 Economy, VPK Item Unlock, Store, Style, Crate & Socket GC Handlers */

#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/econ_unlock_items.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_session_hub.h"
#include "gc_common/gc_message_router.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_set>
#include <vector>
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <dota/dota_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

bool Steam_Game_Coordinator::GBE_PatchDotaLoginCacheSubscribedInventory(std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (message.size() < sizeof(hdr) + hdr.m_cubProtoBufExtHdr)
        return false;

    const char *proto_header_ptr = message.data() + sizeof(hdr);
    const char *body_ptr = proto_header_ptr + hdr.m_cubProtoBufExtHdr;
    const size_t body_size = message.size() - sizeof(hdr) - hdr.m_cubProtoBufExtHdr;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(body_ptr, static_cast<int>(body_size)))
        return false;

    auto *objects = protomsg.mutable_objects();
    const CSteamID steam_id = settings->get_local_steam_id();
    const auto &local_items = load_items_from_file();
    bool patched_items = false;

    for (int i = 0; i < objects->size(); ++i) {
        auto *object = objects->Mutable(i);
        if (object->type_id() != 1u)
            continue;

        object->clear_object_data();
        for (const Econ_Item &item : local_items) {
            object->add_object_data(item_to_gcprotobuf(item, steam_id));
        }

        patched_items = true;
        break;
    }

    if (!patched_items) {
        auto *object = protomsg.add_objects();
        object->set_type_id(1u);
        for (const Econ_Item &item : local_items) {
            object->add_object_data(item_to_gcprotobuf(item, steam_id));
        }
    }

    // Dota 2: inject all cosmetic items from VPK items_game.txt
    // Controlled by GBE_DOTA_UNLOCK_ITEMS env var: "0" to disable, "1" or unset to enable
    // GBE_DOTA_UNLOCK_ITEMS_MAX limits the count (default: no limit)
    if (gc_profile == GC_PROFILE_DOTA2) {
        auto &vpk_cache = gbe::dota::GetDotaSessionHub().vpk_schema_cache();
        bool &vpk_items_loaded = vpk_cache.loaded;
        std::vector<GBE_DotaItemDef> &vpk_item_defs = vpk_cache.item_defs;
        GBE_DotaStyleUnlockInfo &vpk_style_unlock = vpk_cache.style_unlock;
        bool &vpk_items_disabled = vpk_cache.disabled;

        if (!vpk_items_loaded) {
            vpk_items_loaded = true;
            const char *env_disable = std::getenv("GBE_DOTA_UNLOCK_ITEMS");
            if (env_disable && std::string(env_disable) == "0") {
                vpk_items_disabled = true;
                GBE_GC_DebugLog("GC_DOTA_ITEMS", "VPK item unlock disabled via GBE_DOTA_UNLOCK_ITEMS=0");
            } else {
                auto vpk_data = GBE_LoadAllDotaItemsFromVpk();
                vpk_item_defs = std::move(vpk_data.item_defs);
                vpk_style_unlock = vpk_data.style_unlock;
                gbe::dota::GetDotaSessionHub().vpk_loot_data() = std::move(vpk_data.loot_data);
                GBE_GC_DebugLog("GC_DOTA_ITEMS", "loaded %zu cosmetic item defs from VPK items_game.txt (style_unlock_attrs=%s loot_lists=%zu treasures=%zu tools=%zu bundles=%zu)",
                    vpk_item_defs.size(), vpk_style_unlock.found ? "found" : "not_found",
                    gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.size(), gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.size(),
                    gbe::dota::GetDotaSessionHub().vpk_loot_data().tool_to_loot_list.size(), gbe::dota::GetDotaSessionHub().vpk_loot_data().bundle_contents.size());

                // Log style diagnostics
                const auto &sd = vpk_data.style_diag;
                GBE_GC_DebugLog("GC_DOTA_STYLES", "multi_style_items=%u locked=%u", sd.multi_style_items, sd.items_with_locked_styles);
                for (const auto &[field_name, count] : sd.style_field_counts) {
                    GBE_GC_DebugLog("GC_DOTA_STYLES", "  field: %s count=%u", field_name.c_str(), count);
                }
                for (const auto &sample : sd.samples) {
                    GBE_GC_DebugLog("GC_DOTA_STYLES", "  sample def=%u styles=%u style1=[%s]",
                        sample.def_index, sample.num_styles, sample.style1_fields.c_str());
                }
            }
        }

        if (!vpk_items_disabled && !vpk_item_defs.empty()) {
            // Max items to inject (default: all, override via GBE_DOTA_UNLOCK_ITEMS_MAX)
            size_t max_items = vpk_item_defs.size();
            const char *env_max = std::getenv("GBE_DOTA_UNLOCK_ITEMS_MAX");
            if (env_max && env_max[0]) {
                try { max_items = std::stoul(env_max); } catch (...) {}
            }

            // Collect existing (def_index, quality) pairs and item_ids from user items to avoid duplicates or ID collisions
            auto make_def_qual_key = [](uint32_t def_idx, uint32_t qual) -> uint64_t {
                return (static_cast<uint64_t>(def_idx) << 16ull) | static_cast<uint64_t>(qual & 0xFFFFu);
            };
            std::unordered_set<uint64_t> existing_def_qual;
            std::unordered_set<uint64_t> used_item_ids;
            for (const Econ_Item &item : local_items) {
                existing_def_qual.insert(make_def_qual_key(item.def, static_cast<uint32_t>(item.quality)));
                used_item_ids.insert(item.id);
            }

            // Find the type_id=1 object (or create one)
            CMsgSOCacheSubscribed_SubscribedType *item_object = nullptr;
            for (int i = 0; i < protomsg.mutable_objects()->size(); ++i) {
                if (protomsg.mutable_objects()->Get(i).type_id() == 1u) {
                    item_object = protomsg.mutable_objects()->Mutable(i);
                    break;
                }
            }
            if (!item_object) {
                item_object = protomsg.add_objects();
                item_object->set_type_id(1u);
            }

            // Deterministic VPK Item IDs derived from def_index + quality tier so equipped/customized
            // items persisted in items.json keep stable IDs across restarts and client patches:
            //   base Unique (4): 0x40000000 + def_index
            //   Glitter    (22): 0x44000000 + def_index
            //   Holo       (23): 0x48000000 + def_index
            //   Gold       (24): 0x4C000000 + def_index
            // Falls back to [0x50000001..] if a legacy items.json entry already occupies the slot.
            const uint32_t account_id = steam_id.GetAccountID();
            uint32_t item_seq = 1;
            uint32_t fallback_seq = 1;
            auto alloc_vpk_item_id = [&](uint32_t preferred_local_id) -> uint64_t {
                uint64_t candidate = (static_cast<uint64_t>(preferred_local_id) << 32ull) | static_cast<uint64_t>(account_id);
                while (used_item_ids.count(candidate) != 0) {
                    candidate = (static_cast<uint64_t>(0x50000000u + fallback_seq++) << 32ull) | static_cast<uint64_t>(account_id);
                }
                used_item_ids.insert(candidate);
                return candidate;
            };
            size_t injected_count = 0;
            size_t skipped_existing_count = 0;

            for (const auto &def : vpk_item_defs) {
                if (injected_count >= max_items) break;

                if (existing_def_qual.count(make_def_qual_key(def.def_index, 4u)) == 0) {
                    const uint32_t pref_base = (def.def_index > 0u && def.def_index < 0x03FFFFFFu)
                        ? (0x40000000u + def.def_index)
                        : (0x50000000u + fallback_seq++);
                    uint64_t item_id = alloc_vpk_item_id(pref_base);

                    CSOEconItem proto_item;
                    proto_item.set_id(item_id);
                    proto_item.set_account_id(account_id);
                    proto_item.set_def_index(def.def_index);
                    proto_item.set_inventory(item_seq);
                    proto_item.set_quantity(1);
                    proto_item.set_level(1);
                    proto_item.set_quality(4); // Unique
                    proto_item.set_flags(0);
                    proto_item.set_origin(0);
                    proto_item.set_in_use(false);
                    proto_item.set_style(0);
                    proto_item.set_original_id(item_id);
                    proto_item.set_contains_equipped_state(false);
                    proto_item.set_contains_equipped_state_v2(false);

                    {
                        auto *attr = proto_item.add_attribute();
                        attr->set_def_index(400u);
                        uint32_t all_unlocked = 0xFFFFFFFFu;
                        std::string val_bytes(reinterpret_cast<const char *>(&all_unlocked), 4);
                        attr->set_value_bytes(val_bytes);
                    }

                    item_object->add_object_data(proto_item.SerializeAsString());

                    Econ_Item mem_item;
                    mem_item.id = item_id;
                    mem_item.def = def.def_index;
                    mem_item.level = 1;
                    mem_item.quality = static_cast<EItemQuality>(4); // Unique
                    mem_item.inv_pos = item_seq;
                    mem_item.quantity = 1;
                    mem_item.flags = 0;
                    mem_item.origin = 0;
                    mem_item.in_use = false;
                    mem_item.original_id = item_id;
                    mem_item.style = 0;
                    mem_item.vpk_auto_injected = true;

                    {
                        Econ_Item_Attribute unlock_attr;
                        unlock_attr.def = 400u;
                        uint32_t all_unlocked = 0xFFFFFFFFu;
                        unlock_attr.value_bytes.assign(reinterpret_cast<const char *>(&all_unlocked), 4);
                        unlock_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
                        mem_item.attributes.push_back(unlock_attr);
                    }

                    items.push_back(mem_item);
                    item_seq++;
                    injected_count++;
                } else {
                    skipped_existing_count++;
                }

                // Inject sticker quality variants (quality field = 22, 23, 24)
                if (def.is_sticker) {
                    static const uint32_t sticker_variant_qualities[] = { 22, 23, 24 };
                    for (uint32_t sq : sticker_variant_qualities) {
                        if (existing_def_qual.count(make_def_qual_key(def.def_index, sq)) != 0) {
                            skipped_existing_count++;
                            continue;
                        }
                        const uint32_t tier_prefix = (sq == 22u) ? 0x44000000u : ((sq == 23u) ? 0x48000000u : 0x4C000000u);
                        const uint32_t pref_var = (def.def_index > 0u && def.def_index < 0x03FFFFFFu)
                            ? (tier_prefix + def.def_index)
                            : (0x50000000u + fallback_seq++);
                        uint64_t var_id = alloc_vpk_item_id(pref_var);

                        CSOEconItem variant_item;
                        variant_item.set_id(var_id);
                        variant_item.set_account_id(account_id);
                        variant_item.set_def_index(def.def_index);
                        variant_item.set_inventory(item_seq);
                        variant_item.set_quantity(1);
                        variant_item.set_level(1);
                        variant_item.set_quality(sq); // 22=Glitter, 23=Holo, 24=Gold
                        variant_item.set_flags(0);
                        variant_item.set_origin(0);
                        variant_item.set_in_use(false);
                        variant_item.set_style(0);
                        variant_item.set_original_id(var_id);
                        variant_item.set_contains_equipped_state(false);
                        variant_item.set_contains_equipped_state_v2(false);

                        item_object->add_object_data(variant_item.SerializeAsString());

                        Econ_Item var_mem;
                        var_mem.id = var_id;
                        var_mem.def = def.def_index;
                        var_mem.level = 1;
                        var_mem.quality = static_cast<EItemQuality>(sq);
                        var_mem.inv_pos = item_seq;
                        var_mem.quantity = 1;
                        var_mem.flags = 0;
                        var_mem.origin = 0;
                        var_mem.in_use = false;
                        var_mem.original_id = var_id;
                        var_mem.style = 0;
                        var_mem.vpk_auto_injected = true;

                        items.push_back(var_mem);
                        item_seq++;
                    }
                }
            }

            GBE_GC_DebugLog("GC_DOTA_ITEMS", "injected %zu CSOEconItem entries from %zu unique defs (skipped %zu existing)",
                injected_count, vpk_item_defs.size(), skipped_existing_count);

            // Ensure ALL existing items have attr=400 with all bits set.
            // Items loaded from items.json may or may not already have attr=400.
            {
                size_t patched_count = 0;
                uint32_t all_unlocked = 0xFFFFFFFFu;
                for (Econ_Item &item : items) {
                    bool found = false;
                    for (auto &attr : item.attributes) {
                        if (attr.def == 400u) {
                            if (attr.value_bytes.size() < 4 ||
                                memcmp(attr.value_bytes.data(), &all_unlocked, 4) != 0) {
                                attr.value_bytes.assign(reinterpret_cast<const char *>(&all_unlocked), 4);
                                patched_count++;
                            }
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        Econ_Item_Attribute unlock_attr;
                        unlock_attr.def = 400u;
                        unlock_attr.value_bytes.assign(reinterpret_cast<const char *>(&all_unlocked), 4);
                        unlock_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
                        item.attributes.push_back(unlock_attr);
                        patched_count++;
                    }
                }
                if (patched_count > 0) {
                    GBE_GC_DebugLog("GC_DOTA_ITEMS", "ensured attr=400 on %zu items (all styles unlocked)", patched_count);
                }
            }
        }
    }

    std::string updated;
    ser_var<ProtoBufMsgHeader_t>(updated, hdr);
    updated.append(proto_header_ptr, hdr.m_cubProtoBufExtHdr);
    protomsg.AppendToString(&updated);
    message.swap(updated);

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "patched login CacheSubscribed inventory items=%zu had_type1=%d total_types=%d",
        local_items.size(),
        patched_items ? 1 : 0,
        protomsg.objects_size()
    );

    return true;
}


bool Steam_Game_Coordinator::GBE_HandleDotaAddSocketRequest(const uint8 *body, size_t body_size, bool has_request_job, uint64 request_job_id)
{
    if (is_server || !body || body_size == 0)
        return false;

    uint64 field1_item_id = 0;
    uint64 field2_item_id = 0;
    uint64 subject_item_id = 0;
    uint64 tool_item_id = 0;
    uint32 socket_index = 0;

    size_t pos = 0;
    while (pos < body_size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(body, body_size, pos, field_number, wire_type, field_offset, value_offset, value_size, field_end))
            break;

        if (wire_type != 0u)
            continue;

        uint64 value = 0;
        size_t tmp = value_offset;
        if (!GBE_ReadVarUint64(body, body_size, tmp, value))
            continue;

        if (field_number == 1u)
            field1_item_id = value;
        else if (field_number == 2u)
            field2_item_id = value;
        else if (field_number == 3u)
            socket_index = static_cast<uint32>(value);
    }

    tool_item_id = field1_item_id;
    subject_item_id = field2_item_id;

    Econ_Item *subject_item = nullptr;
    bool found_tool = (tool_item_id == 0);
    for (Econ_Item &item : items) {
        if (item.id == subject_item_id)
            subject_item = &item;
        if (item.id == tool_item_id)
            found_tool = true;
    }

    if (!subject_item && field1_item_id != 0) {
        for (Econ_Item &item : items) {
            if (item.id == field1_item_id) {
                subject_item = &item;
                subject_item_id = field1_item_id;
                tool_item_id = field2_item_id;
                found_tool = (tool_item_id == 0);
                for (const Econ_Item &tool_candidate : items) {
                    if (tool_candidate.id == tool_item_id) {
                        found_tool = true;
                        break;
                    }
                }
                break;
            }
        }
    }

    uint32 result = 0u;
    uint32 socket_attr_def = 0u;
    if (!subject_item) {
        result = 1u;
    } else {
        static const uint32 kKnownDotaEmptySocketAttrs[] = { 179u, 180u, 181u, 182u, 183u, 184u, 185u, 186u };

        for (uint32 known_attr : kKnownDotaEmptySocketAttrs) {
            bool used = false;
            for (const Econ_Item_Attribute &attr : subject_item->attributes) {
                if (attr.def == known_attr) {
                    used = true;
                    break;
                }
            }
            if (!used) {
                socket_attr_def = known_attr;
                break;
            }
        }

        if (socket_attr_def == 0u) {
            result = 1u;
        } else {
            Econ_Item_Attribute socket_attr{};
            socket_attr.def = socket_attr_def;
            socket_attr.type = Econ_Item_Attribute::ATTR_TYPE_STRING;
            socket_attr.value = 0.0f;
            std::string socket_payload;
            GBE_AppendProtoVarIntField(socket_payload, 1u, subject_item_id);
            GBE_AppendProtoVarIntField(socket_payload, 2u, socket_attr_def);
            GBE_AppendProtoBytesField(socket_attr.value_bytes, 1u, socket_payload);
            subject_item->attributes.push_back(socket_attr);

            save_items_to_file();
            callback_item_updated(settings->get_local_steam_id(), *subject_item);
        }
    }

    std::string response_body;
    GBE_AppendProtoVarIntField(response_body, 1u, result);
    if (subject_item_id != 0)
        GBE_AppendProtoVarIntField(response_body, 2u, subject_item_id);
    if (socket_attr_def != 0u)
        GBE_AppendProtoVarIntField(response_body, 3u, socket_attr_def);

    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaAddSocketResponse, has_request_job, request_job_id, response_body, response_message);
    push_incoming_now(GBE_kDotaAddSocketResponse | GBE_kProtoMask, response_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "add socket req=1087 resp=1090 result=%u subject_item=0x%llx tool_item=0x%llx found_subject=%u found_tool=%u socket_index=%u attr_def=%u source_job=%llu size=%zu",
        result,
        static_cast<unsigned long long>(subject_item_id),
        static_cast<unsigned long long>(tool_item_id),
        subject_item ? 1u : 0u,
        found_tool ? 1u : 0u,
        socket_index,
        socket_attr_def,
        static_cast<unsigned long long>(request_job_id),
        response_message.size()
    );

    return true;
}


bool Steam_Game_Coordinator::GBE_HandleDotaDirectEconRequest(
    uint32 request_emsg,
    const uint8 *body,
    size_t body_size,
    bool has_source_job,
    uint64 source_job)
{
    if (request_emsg == GBE_kDotaUnlockItemStyle) {
        uint64 unlock_item_id = 0;
        uint32 unlock_style_index = 255u;
        uint64 consumable_item_id = 0;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), unlock_item_id);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), unlock_style_index);
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 3u), consumable_item_id);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "received direct 2571 UnlockItemStyle source_job=%llu item_id=0x%llx style_index=%u consumable=0x%llx body_size=%zu",
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(unlock_item_id),
            unlock_style_index,
            static_cast<unsigned long long>(consumable_item_id),
            body_size
        );

        // Step 1: Update item's attr 400 (unlocked styles bitmask) BEFORE replying
        if (unlock_item_id != 0 && unlock_style_index != 255u) {
            for (Econ_Item &item : items) {
                if (item.id == unlock_item_id) {
                    // Also update item.style to the requested style
                    item.style = static_cast<uint8>(unlock_style_index);
                    // Find or create attr 400
                    bool found_attr = false;
                    for (auto &attr : item.attributes) {
                        if (attr.def == 400u) {
                            uint32_t current_val = 0;
                            if (attr.value_bytes.size() >= 4) {
                                memcpy(&current_val, attr.value_bytes.data(), 4);
                            }
                            current_val |= (1u << unlock_style_index);
                            attr.value_bytes.assign(reinterpret_cast<const char *>(&current_val), 4);
                            found_attr = true;
                            break;
                        }
                    }
                    if (!found_attr) {
                        Econ_Item_Attribute unlock_attr;
                        unlock_attr.def = 400u;
                        uint32_t val = 0xFFFFFFFFu; // unlock all styles in LAN
                        unlock_attr.value_bytes.assign(reinterpret_cast<const char *>(&val), 4);
                        unlock_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
                        item.attributes.push_back(unlock_attr);
                    }
                    // Push SO update immediately (emsg=22 CMsgSOSingleObject) via push_incoming_now
                    {
                        uint32 msg_type_so = ESOMsg::k_ESOMsg_Update | protobuf_mask;
                        std::string so_message = build_protomsg_header(msg_type_so);
                        CMsgSOSingleObject so_msg;
                        so_msg.set_owner(settings->get_local_steam_id().ConvertToUint64());
                        so_msg.set_type_id(1);
                        so_msg.set_object_data(item_to_gcprotobuf(item, settings->get_local_steam_id()));
                        so_msg.AppendToString(&so_message);
                        push_incoming_now(msg_type_so, so_message);
                    }
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "2571 unlock: updated attr=400 for item 0x%llx style_bit=%u and pushed SO update (immediate)",
                        static_cast<unsigned long long>(unlock_item_id),
                        unlock_style_index
                    );
                    break;
                }
            }
        }

        // Step 2: Consume the consumable item (delete from inventory + push SO Destroy immediately)
        if (consumable_item_id != 0) {
            for (auto it = items.begin(); it != items.end(); ++it) {
                if (it->id == consumable_item_id) {
                    items.erase(it);
                    // Push SO Destroy immediately (emsg=24 CMsgSOSingleObject)
                    {
                        uint32 msg_type_del = ESOMsg::k_ESOMsg_Destroy | protobuf_mask;
                        std::string del_message = build_protomsg_header(msg_type_del);
                        CMsgSOSingleObject del_msg;
                        del_msg.set_owner(settings->get_local_steam_id().ConvertToUint64());
                        del_msg.set_type_id(1);
                        CSOEconItem del_proto_item;
                        del_proto_item.set_id(consumable_item_id);
                        del_msg.set_object_data(del_proto_item.SerializeAsString());
                        del_msg.AppendToString(&del_message);
                        push_incoming_now(msg_type_del, del_message);
                    }
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "2571 unlock: consumed item 0x%llx (SO Destroy pushed immediate)",
                        static_cast<unsigned long long>(consumable_item_id)
                    );
                    break;
                }
            }
        }

        // Step 3: Build and send 2572 response
        std::string resp_body;
        GBE_AppendProtoVarIntField(resp_body, 1u, 0u); // k_UnlockStyle_Succeeded
        if (unlock_item_id != 0)
            GBE_AppendProtoVarIntField(resp_body, 2u, unlock_item_id);
        if (unlock_style_index != 255u)
            GBE_AppendProtoVarIntField(resp_body, 3u, unlock_style_index);

        std::string response_message;
        GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaUnlockItemStyleResponse, has_source_job, source_job, resp_body, response_message);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=2571 resp=2572 source_job=%llu size=%zu note=unlock style success item_id=0x%llx style_index=%u",
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            static_cast<unsigned long long>(unlock_item_id),
            unlock_style_index
        );
        push_incoming_now(GBE_kDotaUnlockItemStyleResponse | GBE_kProtoMask, response_message);

        return true;
    }

    // Handle k_EMsgClientToGCSetItemStyle (2577) -> reply 2578
    // Proto: CMsgClientToGCSetItemStyle { optional uint64 item_id = 1; optional uint32 style_index = 2 [default = 255]; }
    // Proto: CMsgClientToGCSetItemStyleResponse { optional ESetStyle response = 1 [default = k_SetStyle_Succeeded]; }
    if (request_emsg == GBE_kDotaSetItemStyle) {
        uint64 style_item_id = 0;
        uint32 style_index = 255u;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), style_item_id);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), style_index);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "received direct 2577 SetItemStyle source_job=%llu item_id=0x%llx style_index=%u body_size=%zu",
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(style_item_id),
            style_index,
            body_size
        );

        bool found = false;
        if (style_item_id != 0 && style_index != 255u) {
            for (Econ_Item &item : items) {
                if (item.id != style_item_id)
                    continue;
                item.style = static_cast<uint8>(style_index);
                found = true;

                // Push SO update (emsg=21) so the client immediately sees the style change
                callback_item_updated(settings->get_local_steam_id(), item);

                // Forward style change to server GC if active
                if (gc_profile == GC_PROFILE_DOTA2 && !is_server) {
                    Steam_Client *steam_client = get_steam_client();
                    Steam_Game_Coordinator *server_gc = steam_client ? steam_client->steam_gameserver_game_coordinator : nullptr;
                    if (server_gc && server_gc->GBE_HasActiveServerLobby(GBE_local_lobby.lobby_id)) {
                        GBE_PushDotaPlayerEquippedItemsCacheToGC(server_gc, settings->get_local_steam_id(), items, true, "set_item_style_forward");
                    }
                }

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "applied style: item_id=0x%llx new_style=%u",
                    static_cast<unsigned long long>(style_item_id),
                    style_index
                );
                break;
            }
            if (found)
                save_items_to_file();
        }

        // Build 2578 response: field 1 varint = 0 (k_SetStyle_Succeeded)
        std::string resp_body;
        GBE_AppendProtoVarIntField(resp_body, 1u, 0u);

        std::string response_message;
        GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaSetItemStyleResponse, has_source_job, source_job, resp_body, response_message);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=2577 resp=2578 source_job=%llu size=%zu found=%d style_index=%u",
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            (int)found,
            style_index
        );
        push_incoming_now(GBE_kDotaSetItemStyleResponse | GBE_kProtoMask, response_message);
        return true;
    }


    if (request_emsg == 2569u) {
        // Parse the repeated equips (field 1, length-delimited sub-messages)
        struct EquipOp { uint64_t item_id; uint32_t new_class; uint32_t new_slot; uint32_t style_index; };
        std::vector<EquipOp> equip_ops;
        {
            size_t offset = 0;
            while (offset < body_size) {
                if (body[offset] != 0x0a) break;
                offset++;
                uint64_t sub_len = 0;
                unsigned shift = 0;
                while (offset < body_size) {
                    uint8_t b = body[offset++];
                    sub_len |= (uint64_t)(b & 0x7F) << shift;
                    shift += 7;
                    if (!(b & 0x80)) break;
                }
                if (offset + sub_len > body_size) break;
                const uint8_t *sub = body + offset;
                size_t sub_off = 0;
                EquipOp op{0, 0, 0, 255};
                while (sub_off < sub_len) {
                    uint8_t tag = sub[sub_off++];
                    uint32_t field_num = tag >> 3;
                    uint32_t wire_type = tag & 0x07;
                    if (wire_type == 0) {
                        uint64_t val = 0;
                        unsigned s = 0;
                        while (sub_off < sub_len) {
                            uint8_t b = sub[sub_off++];
                            val |= (uint64_t)(b & 0x7F) << s;
                            s += 7;
                            if (!(b & 0x80)) break;
                        }
                        if (field_num == 1) op.item_id = val;
                        else if (field_num == 2) op.new_class = (uint32_t)val;
                        else if (field_num == 3) op.new_slot = (uint32_t)val;
                        else if (field_num == 4) op.style_index = (uint32_t)val;
                    } else {
                        break;
                    }
                }
                offset += (size_t)sub_len;
                equip_ops.push_back(op);
            }
        }

        // Apply equip logic and track which items were modified
        std::unordered_set<uint64_t> modified_item_ids;
        for (size_t ei = 0; ei < equip_ops.size(); ei++) {
            const auto &op = equip_ops[ei];
            bool found_target = false;
            for (Econ_Item &item : items) {
                if (op.item_id != UINT64_MAX && op.item_id != 0 && item.id == op.item_id) {
                    item.equip_states.insert_or_assign(op.new_class, op.new_slot);
                    if (op.style_index != 255u)
                        item.style = static_cast<uint8>(op.style_index);
                    modified_item_ids.insert(item.id);
                    found_target = true;
                } else {
                    auto it = item.equip_states.find(op.new_class);
                    if (it == item.equip_states.end() || it->second != op.new_slot)
                        continue;
                    item.equip_states.erase(it);
                    modified_item_ids.insert(item.id);
                }
            }
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "equip op[%zu]: item_id=0x%llx (%llu) new_class=%u new_slot=%u style_index=%u found=%d items_count=%zu",
                ei,
                static_cast<unsigned long long>(op.item_id),
                static_cast<unsigned long long>(op.item_id),
                op.new_class, op.new_slot,
                op.style_index,
                (int)found_target,
                items.size()
            );
        }
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "equip result: modified_items=%zu total_ops=%zu",
            modified_item_ids.size(), equip_ops.size()
        );

        // Generate a cache version (monotonically increasing timestamp-based)
        const uint64_t equip_cache_version = gbe::dota::GetDotaSessionHub().NextEquipCacheVersion();

        // Build msg 26 (k_ESOMsg_UpdateMultiple = CMsgSOMultipleObjects)
        // Contains: objects_modified (field 2), version (field 3), owner_soid (field 6), service_id (field 7)
        std::string update_message;
        if (!modified_item_ids.empty()) {
            CMsgSOMultipleObjects update_msg;

            // owner_soid: type=1, id=steam_id
            auto *owner = update_msg.mutable_owner_soid();
            owner->set_type(1u);
            owner->set_id(settings->get_local_steam_id().ConvertToUint64());

            // Add modified items (field 2 = repeated SingleObject objects)
            for (uint64_t mid : modified_item_ids) {
                for (const Econ_Item &item : items) {
                    if (item.id != mid) continue;
                    auto *obj = update_msg.add_objects();
                    obj->set_type_id(1);
                    obj->set_object_data(item_to_gcprotobuf(item, settings->get_local_steam_id()));
                    break;
                }
            }

            update_msg.set_version(equip_cache_version);
            update_msg.set_service_id(1u);

            // Serialize into GC message format: emsg(4) + proto_hdr_len(4) + proto_hdr + body
            {
                uint32_t flagged_emsg = 26u | GBE_kProtoMask;
                // Empty proto header (matching official capture)
                uint32_t hdr_len = 0;
                update_message.resize(sizeof(flagged_emsg) + sizeof(hdr_len));
                memcpy(&update_message[0], &flagged_emsg, sizeof(flagged_emsg));
                memcpy(&update_message[sizeof(flagged_emsg)], &hdr_len, sizeof(hdr_len));
                update_msg.AppendToString(&update_message);
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "replying req=2569 resp=26 source_job=%llu size=%zu note=SO cache update modified_items=%zu",
                static_cast<unsigned long long>(source_job),
                update_message.size(),
                modified_item_ids.size()
            );
            push_incoming_now(26u | GBE_kProtoMask, update_message);
        }

        // Build msg 2570 (CMsgClientToGCEquipItemsResponse) with so_cache_version_id
        {
            std::string resp_body;
            // field 1, wire type 1 (fixed64) -> tag = 0x09
            resp_body.push_back(0x09);
            resp_body.append(reinterpret_cast<const char*>(&equip_cache_version), 8);

            std::string response_message;
            uint32_t flagged_emsg = 2570u | GBE_kProtoMask;
            CMsgProtoBufHeader response_protohdr;
            if (has_source_job) {
                response_protohdr.set_job_id_target(source_job);
            }
            response_protohdr.set_job_id_source(18446744073709551615ULL);
            std::string serialized_protohdr = response_protohdr.SerializeAsString();
            uint32_t hdr_len = static_cast<uint32_t>(serialized_protohdr.size());

            response_message.resize(sizeof(flagged_emsg) + sizeof(hdr_len));
            memcpy(&response_message[0], &flagged_emsg, sizeof(flagged_emsg));
            memcpy(&response_message[sizeof(flagged_emsg)], &hdr_len, sizeof(hdr_len));
            response_message += serialized_protohdr;
            response_message += resp_body;

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "replying req=2569 resp=2570 source_job=%llu size=%zu note=equip response count=%zu version=%llu",
                static_cast<unsigned long long>(source_job),
                response_message.size(),
                equip_ops.size(),
                static_cast<unsigned long long>(equip_cache_version)
            );
            push_incoming_now(2570u | GBE_kProtoMask, response_message);
        }

        save_items_to_file();

        // Forward item equip changes to the server GC so the dedicated server
        // can update wearables in real-time (e.g. during strategy phase).
        //
        // [FIX] The server GC's settings->get_local_steam_id() returns the
        // game-server steam ID, not the lobby owner's personal steam ID.  At
        // 7450 time (batch player resources) the server therefore fails to
        // recognise the host as "local" and falls through to all_user_items,
        // which may have no equip_states yet.  Even when equip_states arrive
        // later via network inventory response, the Source 2 engine only
        // creates wearable entities from a CacheSubscribed (emsg=24) that
        // establishes the player's SO cache.  Bare emsg=21/26 arriving
        // *before* any CacheSubscribed for that owner are silently dropped by
        // the engine because no SO cache exists for the owner yet.
        //
        // Fix: before pushing emsg=21/26, always push a full player-item
        // CacheSubscribed (emsg=24, owner_type=1) containing ALL currently
        // equipped items.  This guarantees the engine has a valid SO cache
        // for the player before the individual Create/Update messages arrive,
        // and – crucially – provides the engine with the loadout data it
        // needs to build wearable entities at hero-spawn time.
        if (!is_server && gc_profile == GC_PROFILE_DOTA2 && !update_message.empty()) {
            Steam_Client *steam_client = get_steam_client();
            Steam_Game_Coordinator *server_gc = steam_client ? steam_client->steam_gameserver_game_coordinator : nullptr;
            if (server_gc && server_gc->GBE_HasActiveServerLobby(GBE_local_lobby.lobby_id)) {
                const uint64 player_steam64 = settings->get_local_steam_id().ConvertToUint64();
                const CSteamID player_steam_id = settings->get_local_steam_id();

                // Push to server GC so remote players see host cosmetics
                GBE_PushDotaPlayerEquippedItemsCacheToGC(server_gc, player_steam_id, items, true, "equip_forward_host_resubscribe_server");

                // Step 1: Send emsg=21 (k_ESOMsg_Create) for each modified item
                uint64_t create_version = equip_cache_version - modified_item_ids.size();
                for (uint64_t mid : modified_item_ids) {
                    for (const Econ_Item &item : items) {
                        if (item.id != mid) continue;

                        create_version++;
                        CMsgSOSingleObject create_msg;
                        auto *create_owner = create_msg.mutable_owner_soid();
                        create_owner->set_type(1u);
                        create_owner->set_id(player_steam64);
                        create_msg.set_type_id(1);
                        create_msg.set_object_data(item_to_gcprotobuf(item, player_steam_id));
                        create_msg.set_version(create_version);

                        std::string create_message;
                        GBE_BuildDotaZeroHeaderPayload(21u, create_msg.SerializeAsString(), create_message);
                        server_gc->push_incoming_message(21u | GBE_kProtoMask, create_message);
                        break;
                    }
                }

                // Step 2: Send emsg=26 (CMsgSOMultipleObjects) with all modified items
                server_gc->push_incoming_message(26u | GBE_kProtoMask, update_message);

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "forwarded equip to server GC: emsg21_count=%zu emsg26_size=%zu lobby_id=%llu",
                    modified_item_ids.size(),
                    update_message.size(),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
                );
            }

            // Also broadcast equipped items via network so the remote server GC
            // (on the host machine in LAN mode) can build CacheSubscribed for us.
            // This handles the case where we are a remote player and the server GC
            // is in a different process.
            {
                std::vector<const Econ_Item *> equipped_items;
                for (const auto &item : items) {
                    if (!item.equip_states.empty())
                        equipped_items.push_back(&item);
                }

                if (!equipped_items.empty()) {
                    auto response_msg = new GameServer_Items_Messages::InventoryResponse();
                    response_msg->set_steam_api_call(0);  // 0 = unsolicited push

                    for (const Econ_Item *ep : equipped_items) {
                        auto new_item = response_msg->add_items();
                        new_item->set_id(ep->id);
                        new_item->set_def(ep->def);
                        new_item->set_level(ep->level);
                        new_item->set_quality(static_cast<int32>(ep->quality));
                        new_item->set_inv_pos(ep->inv_pos);
                        new_item->set_quantity(ep->quantity);
                        new_item->set_flags(ep->flags);
                        new_item->set_origin(ep->origin);
                        new_item->set_original_id(ep->original_id);
                        new_item->set_in_use(ep->in_use);
                        new_item->set_style(ep->style);

                        for (const auto &[class_id, slot_id] : ep->equip_states) {
                            auto new_state = new_item->add_equip_states();
                            new_state->set_class_id(class_id);
                            new_state->set_slot_id(slot_id);
                        }

                        for (const Econ_Item_Attribute &attr : ep->attributes) {
                            auto new_attr = new_item->add_attributes();
                            new_attr->set_def(attr.def);
                            new_attr->set_value(attr.value);
                            new_attr->set_value_bytes(attr.value_bytes);
                        }
                    }

                    auto gameserver_items_msg = new GameServer_Items_Messages();
                    gameserver_items_msg->set_type(GameServer_Items_Messages::Response_Inventory);
                    gameserver_items_msg->set_is_gc(true);
                    gameserver_items_msg->set_allocated_inventory_response(response_msg);

                    Common_Message msg{};
                    msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
                    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
                    network->sendToAllGameservers(&msg, true);

                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "broadcast equipped items to gameservers via network: steam64=%llu equipped_items=%zu",
                        static_cast<unsigned long long>(settings->get_local_steam_id().ConvertToUint64()),
                        equipped_items.size()
                    );
                }
            }
        }

        // [FIX] When the local player (host) equips items during an active game,
        // the lobby snapshot that was previously replayed is now stale.  Reset the
        // flag so the next GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot call will
        // rebuild and push a fresh Lobby CacheSubscribed (emsg=24) containing the
        // updated equipped items.  Without this, the host's game client never
        // receives the updated wearable data for its own hero.
        if (!is_server && gc_profile == GC_PROFILE_DOTA2 &&
            GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 &&
            GBE_local_lobby.state == 2u && GBE_local_lobby.game_state >= 2u &&
            GBE_dota_private_lobby_snapshot_replayed) {
            GBE_dota_private_lobby_snapshot_replayed = false;
            GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot("equip_items_refresh");
        }

        return true;
    }


    switch (request_emsg) {
        case 8209: {
            // CMsgDOTAClaimEventAction -> CMsgDOTAClaimEventActionResponse
            gamecoordinator::dota::CMsgDOTAClaimEventAction req_proto;
            (void)req_proto.ParseFromArray(body, static_cast<int>(body_size));
            const uint32 claim_event_id = req_proto.event_id();
            const uint32 claim_action_id = req_proto.action_id();

            gamecoordinator::dota::CMsgDOTAClaimEventActionResponse resp_proto;
            resp_proto.set_result(0u);
            auto *reward = resp_proto.add_reward_results();
            reward->set_grant_index(0u);
            reward->set_score_index(0u);
            reward->set_reward_index(0u);
            reward->set_action_id(claim_action_id);
            resp_proto.set_action_id(claim_action_id);

            std::string claim_response;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8210u, has_source_job, source_job, resp_proto.SerializeAsString(), claim_response);
            push_incoming_now(8210u | GBE_kProtoMask, claim_response);

            GBE_GC_DebugLog("GC_DOTA_DIRECT", "claim event action -> success event=%u action=%u source_job=%llu",
                claim_event_id, claim_action_id, static_cast<unsigned long long>(source_job));
            return true;
        }
        case 2510: {
            // StorePurchaseInit - client wants to buy an item from the store.
            gamecoordinator::dota::CGCStorePurchaseInit purchase_req;
            uint32_t purchased_def = 0;
            uint32_t purchased_qty = 1;
            if (purchase_req.ParseFromArray(body, static_cast<int>(body_size))) {
                for (int li = 0; li < purchase_req.line_items_size(); ++li) {
                    const auto &item_line = purchase_req.line_items(li);
                    if (item_line.has_item_def_id() && item_line.item_def_id() != 0) {
                        purchased_def = item_line.item_def_id();
                        if (item_line.has_quantity() && item_line.quantity() > 0)
                            purchased_qty = item_line.quantity();
                        break;
                    }
                }
            }

            if (purchased_def == 0) {
                GBE_GC_DebugLog("GC_DOTA_DIRECT", "StorePurchaseInit failed to parse item_def_id body_size=%zu", body_size);
                return true;
            }

            // Build StorePurchaseInitResponse (msg 2511): result=1, txn_id=fake
            {
                gamecoordinator::dota::CGCStorePurchaseInitResponse resp_proto;
                resp_proto.set_result(1);
                resp_proto.set_txn_id(static_cast<uint64_t>(0xBEEF0000u) | purchased_def);

                std::string response_message;
                GBE_BuildDotaJobReplyOrZeroHeaderPayload(2511u, has_source_job, source_job, resp_proto.SerializeAsString(), response_message);
                push_incoming_now(2511u | GBE_kProtoMask, response_message);
            }

            // Grant the purchased item to inventory
            {
                CSteamID player_steam_id = settings->get_local_steam_id();
                uint32_t account_id = player_steam_id.GetAccountID();

                for (uint32_t qi = 0; qi < purchased_qty; qi++) {
                    uint32_t seq = static_cast<uint32_t>(items.size()) + 1;
                    uint64_t new_item_id = (static_cast<uint64_t>(0x50000000u + seq) << 32ull) | static_cast<uint64_t>(account_id);

                    Econ_Item item;
                    item.id = new_item_id;
                    item.def = purchased_def;
                    item.level = 1;
                    item.quality = static_cast<EItemQuality>(4);
                    item.inv_pos = seq;
                    item.quantity = 1;
                    item.flags = 0;
                    item.origin = 2; // purchased
                    item.in_use = false;
                    item.original_id = new_item_id;
                    item.style = 0;
                    items.push_back(item);

                    // Notify client via SOCreate (msg 21 = k_ESOMsg_Create)
                    CSOEconItem proto_item;
                    proto_item.set_id(new_item_id);
                    proto_item.set_account_id(account_id);
                    proto_item.set_def_index(purchased_def);
                    proto_item.set_inventory(seq);
                    proto_item.set_quantity(1);
                    proto_item.set_level(1);
                    proto_item.set_quality(4);
                    proto_item.set_flags(0);
                    proto_item.set_origin(2);
                    proto_item.set_in_use(false);
                    proto_item.set_style(0);
                    proto_item.set_original_id(new_item_id);

                    CMsgSOSingleObject create_msg;
                    create_msg.set_type_id(1);
                    create_msg.set_object_data(proto_item.SerializeAsString());
                    create_msg.set_version(0);

                    std::string create_body = create_msg.SerializeAsString();
                    std::string create_response;
                    GBE_BuildDotaZeroHeaderPayload(21u, create_body, create_response);
                    push_incoming_now(21u | GBE_kProtoMask, create_response);
                }

                save_items_to_file();
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "StorePurchaseInit success def=%u qty=%u source_job=%llu",
                purchased_def, purchased_qty,
                static_cast<unsigned long long>(source_job)
            );
            return true;
        }
        case 1092: {
            // k_EMsgGCRequestCrateItems -> k_EMsgGCRequestCrateItemsResponse (1093)
            gamecoordinator::dota::CMsgGCRequestCrateItems crate_req;
            (void)crate_req.ParseFromArray(body, static_cast<int>(body_size));
            const uint32 crate_def = crate_req.crate_item_def();

            gamecoordinator::dota::CMsgGCRequestCrateItemsResponse crate_resp;
            crate_resp.set_response(0u); // k_Succeeded
            auto tll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.find(crate_def);
            if (tll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.end()) {
                auto ll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.find(tll_it->second);
                if (ll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.end()) {
                    for (const auto &entry_name : ll_it->second) {
                        auto def_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.find(entry_name);
                        if (def_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.end()) {
                            crate_resp.add_item_defs(def_it->second);
                        }
                    }
                }
            }
            std::string response_message;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(1093u, has_source_job, source_job, crate_resp.SerializeAsString(), response_message);
            push_incoming_now(1093u | GBE_kProtoMask, response_message);
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "RequestCrateItems -> success crate_def=%u source_job=%llu",
                crate_def, static_cast<unsigned long long>(source_job));
            return true;
        }
        case 1025: {
            // k_EMsgGCUseItemRequest -> k_EMsgGCUseItemResponse (1026)
            // Client wants to "use" an item (open a treasure).
            // Find the item in inventory, get its def_index, look up loot list,
            // pick a random item, grant it, then respond.
            uint64 use_item_id = 0;
            {
                size_t pos = 0;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe)) break;
                    if (fn == 1u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        use_item_id = v;
                    } else if (fn == 1u && wt == 1u) {
                        if (vo + 8 <= body_size) memcpy(&use_item_id, body + vo, 8);
                    }
                }
            }
            // Find item def_index from inventory
            uint32 item_def = 0;
            for (const auto &inv_item : items) {
                if (inv_item.id == use_item_id) { item_def = inv_item.def; break; }
            }
            // Try to open as treasure: look up loot list
            uint32 granted_def = 0;
            std::string resolved_loot_list;
            auto tll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.find(item_def);
            if (tll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.end()) {
                resolved_loot_list = tll_it->second;
            } else {
                // Try tool.usage.loot_list path (gem packs, gifts, etc.)
                auto tool_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().tool_to_loot_list.find(item_def);
                if (tool_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().tool_to_loot_list.end()) {
                    resolved_loot_list = tool_it->second;
                }
            }
            if (!resolved_loot_list.empty()) {
                auto ll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.find(resolved_loot_list);
                if (ll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.end() && !ll_it->second.empty()) {
                    // Pick random item from loot list
                    size_t idx = static_cast<size_t>(rand()) % ll_it->second.size();
                    const std::string &chosen_name = ll_it->second[idx];
                    auto def_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.find(chosen_name);
                    if (def_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.end()) {
                        granted_def = def_it->second;
                    }
                }
            }
            // Grant the item if we found one
            if (granted_def != 0) {
                CSteamID player_steam_id = settings->get_local_steam_id();
                uint32_t account_id = player_steam_id.GetAccountID();
                uint32_t seq = static_cast<uint32_t>(items.size()) + 1;
                uint64_t new_item_id = (static_cast<uint64_t>(0x60000000u + seq) << 32ull) | static_cast<uint64_t>(account_id);

                Econ_Item new_item;
                new_item.id = new_item_id;
                new_item.def = granted_def;
                new_item.level = 1;
                new_item.quality = static_cast<EItemQuality>(4);
                new_item.inv_pos = seq;
                new_item.quantity = 1;
                new_item.flags = 0;
                new_item.origin = 8; // opened from crate
                new_item.in_use = false;
                new_item.original_id = new_item_id;
                new_item.style = 0;
                items.push_back(new_item);

                CSOEconItem proto_item;
                proto_item.set_id(new_item_id);
                proto_item.set_account_id(account_id);
                proto_item.set_def_index(granted_def);
                proto_item.set_inventory(seq);
                proto_item.set_quantity(1);
                proto_item.set_level(1);
                proto_item.set_quality(4);
                proto_item.set_flags(0);
                proto_item.set_origin(8);
                proto_item.set_in_use(false);
                proto_item.set_style(0);
                proto_item.set_original_id(new_item_id);

                CMsgSOSingleObject create_msg;
                create_msg.set_type_id(1);
                create_msg.set_object_data(proto_item.SerializeAsString());
                create_msg.set_version(0);
                std::string create_body = create_msg.SerializeAsString();
                std::string create_response;
                GBE_BuildDotaZeroHeaderPayload(21u, create_body, create_response);
                push_incoming_now(21u | GBE_kProtoMask, create_response);

                save_items_to_file();
            }
            // Response
            std::string resp_body;
            GBE_AppendProtoVarIntField(resp_body, 1u, granted_def != 0 ? 4u : 0u); // ItemUsed_ItemsGranted or ItemUsed
            std::string response_message;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(1026u, has_source_job, source_job, resp_body, response_message);
            push_incoming_now(1026u | GBE_kProtoMask, response_message);
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "UseItemRequest -> item_id=0x%llx def=%u granted_def=%u source_job=%llu",
                static_cast<unsigned long long>(use_item_id), item_def, granted_def,
                static_cast<unsigned long long>(source_job));
            return true;
        }
        case 2574: {
            // k_EMsgClientToGCUnlockCrate -> k_EMsgClientToGCUnlockCrateResponse (2575)
            // Open a treasure chest. Find crate in inventory, pick random from loot list, grant it.
            uint64 crate_item_id = 0;
            uint64 key_item_id = 0;
            {
                size_t pos = 0;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe)) break;
                    if (fn == 1u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        crate_item_id = v;
                    } else if (fn == 2u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        key_item_id = v;
                    }
                }
            }
            // Find crate def_index
            uint32 crate_def = 0;
            for (const auto &inv_item : items) {
                if (inv_item.id == crate_item_id) { crate_def = inv_item.def; break; }
            }
            // Pick random item from loot list
            std::vector<uint32> granted_defs;
            auto tll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.find(crate_def);
            if (tll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().treasure_to_loot_list.end()) {
                auto ll_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.find(tll_it->second);
                if (ll_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().loot_lists.end() && !ll_it->second.empty()) {
                    size_t idx = static_cast<size_t>(rand()) % ll_it->second.size();
                    const std::string &chosen_name = ll_it->second[idx];
                    auto def_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.find(chosen_name);
                    if (def_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.end()) {
                        granted_defs.push_back(def_it->second);
                    }
                }
            }
            // Grant items
            CSteamID player_steam_id = settings->get_local_steam_id();
            uint32_t account_id = player_steam_id.GetAccountID();
            for (uint32 gdef : granted_defs) {
                uint32_t seq = static_cast<uint32_t>(items.size()) + 1;
                uint64_t new_item_id = (static_cast<uint64_t>(0x61000000u + seq) << 32ull) | static_cast<uint64_t>(account_id);

                Econ_Item new_item;
                new_item.id = new_item_id;
                new_item.def = gdef;
                new_item.level = 1;
                new_item.quality = static_cast<EItemQuality>(4);
                new_item.inv_pos = seq;
                new_item.quantity = 1;
                new_item.flags = 0;
                new_item.origin = 8;
                new_item.in_use = false;
                new_item.original_id = new_item_id;
                new_item.style = 0;
                items.push_back(new_item);

                CSOEconItem proto_item;
                proto_item.set_id(new_item_id);
                proto_item.set_account_id(account_id);
                proto_item.set_def_index(gdef);
                proto_item.set_inventory(seq);
                proto_item.set_quantity(1);
                proto_item.set_level(1);
                proto_item.set_quality(4);
                proto_item.set_flags(0);
                proto_item.set_origin(8);
                proto_item.set_in_use(false);
                proto_item.set_style(0);
                proto_item.set_original_id(new_item_id);

                CMsgSOSingleObject create_msg;
                create_msg.set_type_id(1);
                create_msg.set_object_data(proto_item.SerializeAsString());
                create_msg.set_version(0);
                std::string create_body = create_msg.SerializeAsString();
                std::string create_response;
                GBE_BuildDotaZeroHeaderPayload(21u, create_body, create_response);
                push_incoming_now(21u | GBE_kProtoMask, create_response);
            }
            if (!granted_defs.empty()) save_items_to_file();
            // Build response with granted items
            std::string resp_body;
            GBE_AppendProtoVarIntField(resp_body, 1u, 0u); // k_EGCMsgResponseOK
            for (uint32 gdef : granted_defs) {
                // CMsgClientToGCUnlockCrateResponse.Item: field 1=item_id, field 2=def_index
                std::string item_sub;
                GBE_AppendProtoVarIntField(item_sub, 2u, gdef);
                GBE_AppendProtoBytesField(resp_body, 2u, item_sub);
            }
            std::string response_message;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(2575u, has_source_job, source_job, resp_body, response_message);
            push_incoming_now(2575u | GBE_kProtoMask, response_message);
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "UnlockCrate -> OK crate_id=0x%llx crate_def=%u granted=%zu source_job=%llu",
                static_cast<unsigned long long>(crate_item_id), crate_def,
                granted_defs.size(), static_cast<unsigned long long>(source_job));
            return true;
        }
        case 2576: {
            // k_EMsgClientToGCUnpackBundle -> k_EMsgClientToGCUnpackBundleResponse (2567)
            // Unpack a bundle: grant all contained items.
            uint64 bundle_item_id = 0;
            {
                size_t pos = 0;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe)) break;
                    if (fn == 1u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        bundle_item_id = v;
                    }
                }
            }
            // Find bundle def_index
            uint32 bundle_def = 0;
            for (const auto &inv_item : items) {
                if (inv_item.id == bundle_item_id) { bundle_def = inv_item.def; break; }
            }
            // Look up bundle contents and grant all items
            std::vector<uint32> granted_defs;
            auto bc_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().bundle_contents.find(bundle_def);
            if (bc_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().bundle_contents.end()) {
                for (const auto &item_name : bc_it->second) {
                    auto def_it = gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.find(item_name);
                    if (def_it != gbe::dota::GetDotaSessionHub().vpk_loot_data().name_to_def.end()) {
                        granted_defs.push_back(def_it->second);
                    }
                }
            }
            // Grant items
            CSteamID player_steam_id2 = settings->get_local_steam_id();
            uint32_t account_id2 = player_steam_id2.GetAccountID();
            for (uint32 gdef : granted_defs) {
                uint32_t seq = static_cast<uint32_t>(items.size()) + 1;
                uint64_t new_item_id = (static_cast<uint64_t>(0x62000000u + seq) << 32ull) | static_cast<uint64_t>(account_id2);

                Econ_Item new_item;
                new_item.id = new_item_id;
                new_item.def = gdef;
                new_item.level = 1;
                new_item.quality = static_cast<EItemQuality>(4);
                new_item.inv_pos = seq;
                new_item.quantity = 1;
                new_item.flags = 0;
                new_item.origin = 8;
                new_item.in_use = false;
                new_item.original_id = new_item_id;
                new_item.style = 0;
                items.push_back(new_item);

                CSOEconItem proto_item;
                proto_item.set_id(new_item_id);
                proto_item.set_account_id(account_id2);
                proto_item.set_def_index(gdef);
                proto_item.set_inventory(seq);
                proto_item.set_quantity(1);
                proto_item.set_level(1);
                proto_item.set_quality(4);
                proto_item.set_flags(0);
                proto_item.set_origin(8);
                proto_item.set_in_use(false);
                proto_item.set_style(0);
                proto_item.set_original_id(new_item_id);

                CMsgSOSingleObject create_msg;
                create_msg.set_type_id(1);
                create_msg.set_object_data(proto_item.SerializeAsString());
                create_msg.set_version(0);
                std::string create_body = create_msg.SerializeAsString();
                std::string create_response;
                GBE_BuildDotaZeroHeaderPayload(21u, create_body, create_response);
                push_incoming_now(21u | GBE_kProtoMask, create_response);
            }
            if (!granted_defs.empty()) save_items_to_file();
            // Response
            std::string resp_body;
            GBE_AppendProtoVarIntField(resp_body, 2u, 0u); // k_UnpackBundle_Succeeded
            for (uint32 gdef : granted_defs) {
                GBE_AppendProtoVarIntField(resp_body, 3u, gdef); // unpacked_item_def_indexes
            }
            std::string response_message;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(2567u, has_source_job, source_job, resp_body, response_message);
            push_incoming_now(2567u | GBE_kProtoMask, response_message);
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "UnpackBundle -> Succeeded bundle_id=0x%llx bundle_def=%u granted=%zu source_job=%llu",
                static_cast<unsigned long long>(bundle_item_id), bundle_def,
                granted_defs.size(), static_cast<unsigned long long>(source_job));
            return true;
        }
        case 8260: {
            // k_EMsgClientToGCClaimEventActionUsingItem -> k_EMsgClientToGCClaimEventActionUsingItemResponse (8261)
            // Similar to 8209 but uses an item. Parse event_id, action_id, item_id.
            uint32 claim_event_id = 0;
            uint32 claim_action_id = 0;
            uint64 claim_item_id = 0;
            {
                size_t pos = 0;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe)) break;
                    if (fn == 1u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        claim_event_id = static_cast<uint32>(v);
                    } else if (fn == 2u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        claim_action_id = static_cast<uint32>(v);
                    } else if (fn == 3u && wt == 0u) {
                        uint64 v = 0; size_t tmp = vo;
                        GBE_ReadVarUint64(body, body_size, tmp, v);
                        claim_item_id = v;
                    }
                }
            }
            // CMsgClientToGCClaimEventActionUsingItemResponse:
            // field 1 = action_results (CMsgDOTAClaimEventActionResponse sub-message)
            //   sub field 1 = result (0=Success)
            //   sub field 3 = action_id
            std::string action_results;
            GBE_AppendProtoVarIntField(action_results, 1u, 0u); // result = Success
            std::string reward_data;
            GBE_AppendProtoVarIntField(reward_data, 1u, 0u);
            GBE_AppendProtoVarIntField(reward_data, 2u, 0u);
            GBE_AppendProtoVarIntField(reward_data, 3u, 0u);
            GBE_AppendProtoVarIntField(reward_data, 5u, claim_action_id);
            GBE_AppendProtoBytesField(action_results, 2u, reward_data);
            GBE_AppendProtoVarIntField(action_results, 3u, claim_action_id);

            std::string resp_body;
            GBE_AppendProtoBytesField(resp_body, 1u, action_results); // action_results sub-message
            std::string response_message;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8261u, has_source_job, source_job, resp_body, response_message);
            push_incoming_now(8261u | GBE_kProtoMask, response_message);
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "ClaimEventActionUsingItem -> success event=%u action=%u item=0x%llx source_job=%llu",
                claim_event_id, claim_action_id,
                static_cast<unsigned long long>(claim_item_id),
                static_cast<unsigned long long>(source_job));
            return true;
        }
        default:
            break;
    }
    return false;
}
