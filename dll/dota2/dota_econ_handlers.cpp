/* Dota 2 Economy, VPK Item Unlock, Store, Style, Crate & Socket GC Handlers */

#include "dota2/dota_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/econ_item_persistence_policy.h"
#include "dota2/econ_unlock_items.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <random>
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

namespace gbe {
namespace dota {

namespace {

size_t PickRandomLootIndex(size_t count) noexcept {
    if (count <= 1u)
        return 0u;
    thread_local std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<size_t> dist(0u, count - 1u);
    return dist(rng);
}

uint64_t GrantRuntimeDotaItem(
    Steam_Game_Coordinator &host,
    DotaGcCoordinator &coord,
    const gc::GcDeliveryContext &delivery,
    const CSteamID &player_steam_id,
    uint32_t granted_def,
    uint8_t origin_code,
    uint32_t id_prefix,
    std::function<bool(const gc::GcDeliveryContext &, uint32, const std::string &)> send_fn) {
    auto &items = host.mutable_items();
    const uint32_t account_id = player_steam_id.GetAccountID();
    const uint64_t owner_steam64 = player_steam_id.ConvertToUint64();

    uint32_t seq = static_cast<uint32_t>(items.size()) + 1u;
    uint64_t new_item_id = (static_cast<uint64_t>(id_prefix + seq) << 32ull) | static_cast<uint64_t>(account_id);
    while (std::any_of(items.begin(), items.end(), [&](const Econ_Item &it) { return it.id == new_item_id; })) {
        ++seq;
        new_item_id = (static_cast<uint64_t>(id_prefix + seq) << 32ull) | static_cast<uint64_t>(account_id);
    }

    Econ_Item new_item{};
    new_item.id = new_item_id;
    new_item.def = granted_def;
    new_item.level = 1;
    new_item.quality = static_cast<EItemQuality>(4);
    new_item.inv_pos = seq;
    new_item.quantity = 1;
    new_item.flags = 0;
    new_item.origin = origin_code;
    new_item.in_use = false;
    new_item.original_id = new_item_id;
    new_item.style = 0;
    new_item.vpk_auto_injected = false;

    {
        Econ_Item_Attribute unlock_attr{};
        unlock_attr.def = 400u;
        const uint32_t all_unlocked = 0xFFFFFFFFu;
        unlock_attr.value_bytes.assign(reinterpret_cast<const char *>(&all_unlocked), 4);
        unlock_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
        new_item.attributes.push_back(unlock_attr);
    }
    items.push_back(new_item);

    CMsgSOSingleObject create_msg;
    create_msg.set_owner(owner_steam64);
    auto *owner_soid = create_msg.mutable_owner_soid();
    owner_soid->set_type(1u);
    owner_soid->set_id(owner_steam64);
    create_msg.set_type_id(1);
    create_msg.set_object_data(host.serialize_item_to_gcprotobuf(items.back(), player_steam_id));
    create_msg.set_version(GetDotaSessionHub().NextEquipCacheVersion());

    std::string create_response;
    if (GBE_BuildDotaZeroHeaderPayload(21u, create_msg.SerializeAsString(), create_response)) {
        (void)coord;
        send_fn(delivery, 21u, create_response);
    }
    return new_item_id;
}

} // namespace

bool DotaGcCoordinator::PatchLoginCacheSubscribedInventory(std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return false;

    const char *proto_header_ptr = message.data() + sizeof(hdr);
    const char *body_ptr = proto_header_ptr + hdr.m_cubProtoBufExtHdr;
    const size_t body_size = message.size() - sizeof(hdr) - hdr.m_cubProtoBufExtHdr;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(body_ptr, static_cast<int>(body_size)))
        return false;

    auto *objects = protomsg.mutable_objects();
    const CSteamID steam_id = LocalSteamId();
    const auto &local_items = host_.load_items_from_file();
    auto &items = host_.mutable_items();
    bool patched_items = false;

    for (int i = 0; i < objects->size(); ++i) {
        auto *object = objects->Mutable(i);
        if (object->type_id() != 1u)
            continue;

        object->clear_object_data();
        for (const Econ_Item &item : local_items) {
            object->add_object_data(host_.serialize_item_to_gcprotobuf(item, steam_id));
        }

        patched_items = true;
        break;
    }

    if (!patched_items) {
        auto *object = protomsg.add_objects();
        object->set_type_id(1u);
        for (const Econ_Item &item : local_items) {
            object->add_object_data(host_.serialize_item_to_gcprotobuf(item, steam_id));
        }
    }

    {
        const VpkItemSchemaCache &vpk_cache = GetDotaSessionHub().EnsureVpkSchemaLoaded();
        const std::vector<GBE_DotaItemDef> &vpk_item_defs = vpk_cache.item_defs;

        if (!vpk_cache.disabled && !vpk_item_defs.empty()) {
            size_t max_items = vpk_item_defs.size();
            const char *env_max = std::getenv("GBE_DOTA_UNLOCK_ITEMS_MAX");
            if (env_max && env_max[0]) {
                try { max_items = std::stoul(env_max); } catch (...) {}
            }

            auto make_def_qual_key = [](uint32_t def_idx, uint32_t qual) -> uint64_t {
                return (static_cast<uint64_t>(def_idx) << 16ull) | static_cast<uint64_t>(qual & 0xFFFFu);
            };
            std::unordered_set<uint64_t> existing_def_qual;
            std::unordered_set<uint64_t> used_item_ids;
            for (const Econ_Item &item : local_items) {
                existing_def_qual.insert(make_def_qual_key(item.def, static_cast<uint32_t>(item.quality)));
                used_item_ids.insert(item.id);
            }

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

            const uint32_t account_id = steam_id.GetAccountID();
            uint32_t item_seq = 1;
            uint32_t fallback_seq = 1;
            auto alloc_vpk_item_id = [&](uint32_t preferred_local_id) -> uint64_t {
                uint64_t candidate = (static_cast<uint64_t>(preferred_local_id) << 32ull) | static_cast<uint64_t>(account_id);
                while (used_item_ids.count(candidate) != 0) {
                    candidate = (static_cast<uint64_t>(econ::kDotaVpkAutoFallbackPrefix + fallback_seq++) << 32ull) |
                                static_cast<uint64_t>(account_id);
                }
                used_item_ids.insert(candidate);
                return candidate;
            };
            size_t injected_count = 0;
            size_t skipped_existing_count = 0;

            for (const auto &def : vpk_item_defs) {
                if (injected_count >= max_items)
                    break;

                if (existing_def_qual.count(make_def_qual_key(def.def_index, 4u)) == 0) {
                    const uint32_t pref_base = (def.def_index > 0u && def.def_index < 0x03FFFFFFu)
                        ? (econ::kDotaVpkAutoIdPrefixBase + def.def_index)
                        : (econ::kDotaVpkAutoFallbackPrefix + fallback_seq++);
                    const uint64_t item_id = alloc_vpk_item_id(pref_base);

                    CSOEconItem proto_item;
                    proto_item.set_id(item_id);
                    proto_item.set_account_id(account_id);
                    proto_item.set_def_index(def.def_index);
                    proto_item.set_inventory(item_seq);
                    proto_item.set_quantity(1);
                    proto_item.set_level(1);
                    proto_item.set_quality(4);
                    proto_item.set_flags(0);
                    proto_item.set_origin(0);
                    proto_item.set_in_use(false);
                    proto_item.set_style(0);
                    proto_item.set_original_id(item_id);

                    {
                        auto *attr = proto_item.add_attribute();
                        attr->set_def_index(400u);
                        const uint32_t all_unlocked = 0xFFFFFFFFu;
                        attr->set_value_bytes(reinterpret_cast<const char *>(&all_unlocked), 4);
                    }

                    item_object->add_object_data(proto_item.SerializeAsString());

                    Econ_Item mem_item{};
                    mem_item.id = item_id;
                    mem_item.def = def.def_index;
                    mem_item.level = 1;
                    mem_item.quality = static_cast<EItemQuality>(4);
                    mem_item.inv_pos = item_seq;
                    mem_item.quantity = 1;
                    mem_item.flags = 0;
                    mem_item.origin = 0;
                    mem_item.in_use = false;
                    mem_item.original_id = item_id;
                    mem_item.style = 0;
                    mem_item.vpk_auto_injected = true;

                    {
                        Econ_Item_Attribute unlock_attr{};
                        unlock_attr.def = 400u;
                        const uint32_t all_unlocked = 0xFFFFFFFFu;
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
                            : (econ::kDotaVpkAutoFallbackPrefix + fallback_seq++);
                        const uint64_t var_id = alloc_vpk_item_id(pref_var);

                        CSOEconItem variant_item;
                        variant_item.set_id(var_id);
                        variant_item.set_account_id(account_id);
                        variant_item.set_def_index(def.def_index);
                        variant_item.set_inventory(item_seq);
                        variant_item.set_quantity(1);
                        variant_item.set_level(1);
                        variant_item.set_quality(sq);
                        variant_item.set_flags(0);
                        variant_item.set_origin(0);
                        variant_item.set_in_use(false);
                        variant_item.set_style(0);
                        variant_item.set_original_id(var_id);

                        item_object->add_object_data(variant_item.SerializeAsString());

                        Econ_Item var_mem{};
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

            {
                size_t patched_count = 0;
                const uint32_t all_unlocked = 0xFFFFFFFFu;
                for (Econ_Item &item : items) {
                    bool found = false;
                    for (auto &attr : item.attributes) {
                        if (attr.def == 400u) {
                            if (attr.value_bytes.size() < 4 ||
                                std::memcmp(attr.value_bytes.data(), &all_unlocked, 4) != 0) {
                                attr.value_bytes.assign(reinterpret_cast<const char *>(&all_unlocked), 4);
                                patched_count++;
                            }
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        Econ_Item_Attribute unlock_attr{};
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
    if (!protomsg.AppendToString(&updated))
        return false;
    message.swap(updated);

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "patched login CacheSubscribed inventory items=%zu had_type1=%d total_types=%d",
        local_items.size(),
        patched_items ? 1 : 0,
        protomsg.objects_size());

    return true;
}

bool DotaGcCoordinator::HandleAddSocketRequest(const gc::GcDecodedPacket &packet)
{
    if (is_server_ || packet.body.empty())
        return false;

    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();

    uint64 field1_item_id = 0;
    uint64 field2_item_id = 0;
    uint32 socket_index = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), field1_item_id);
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 2u), field2_item_id);
    GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 3u), socket_index);

    uint64 tool_item_id = field1_item_id;
    uint64 subject_item_id = field2_item_id;

    auto &items = host_.mutable_items();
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

            host_.save_items_to_file();
            host_.notify_item_updated(LocalSteamId(), *subject_item);
        }
    }

    std::string response_body;
    GBE_AppendProtoVarIntField(response_body, 1u, result);
    if (subject_item_id != 0)
        GBE_AppendProtoVarIntField(response_body, 2u, subject_item_id);
    if (socket_attr_def != 0u)
        GBE_AppendProtoVarIntField(response_body, 3u, socket_attr_def);

    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        GBE_kDotaAddSocketResponse, packet.has_source_job, packet.source_job_id, response_body, response_message);
    SendGcPacket(packet.delivery, GBE_kDotaAddSocketResponse, response_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "add socket req=1087 resp=1090 result=%u subject_item=0x%llx tool_item=0x%llx found_subject=%u found_tool=%u socket_index=%u attr_def=%u source_job=%llu wrapped=%d",
        result,
        static_cast<unsigned long long>(subject_item_id),
        static_cast<unsigned long long>(tool_item_id),
        subject_item ? 1u : 0u,
        found_tool ? 1u : 0u,
        socket_index,
        socket_attr_def,
        static_cast<unsigned long long>(packet.source_job_id),
        packet.delivery.wrapped ? 1 : 0);

    return true;
}

bool DotaGcCoordinator::HandleUnlockItemStyleRequest(const gc::GcDecodedPacket &packet)
{
    auto &items = host_.mutable_items();
    gamecoordinator::dota::CMsgClientToGCUnlockItemStyle req_proto;
    (void)req_proto.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()));

    const uint64 unlock_item_id = req_proto.item_to_unlock();
    const uint32 unlock_style_index = req_proto.has_style_index() ? req_proto.style_index() : 255u;

    bool dirty = false;
    // Guard against >= 32 shift UB on 32-bit unlocked style bitmask.
    if (unlock_item_id != 0 && unlock_style_index < 32u) {
        for (Econ_Item &item : items) {
            if (item.id == unlock_item_id) {
                item.style = static_cast<uint8>(unlock_style_index);
                dirty = true;
                bool found_attr = false;
                for (auto &attr : item.attributes) {
                    if (attr.def == 400u) {
                        uint32_t current_val = 0;
                        if (attr.value_bytes.size() >= 4)
                            std::memcpy(&current_val, attr.value_bytes.data(), 4);
                        current_val |= (1u << unlock_style_index);
                        attr.value_bytes.assign(reinterpret_cast<const char *>(&current_val), 4);
                        found_attr = true;
                        break;
                    }
                }
                if (!found_attr) {
                    Econ_Item_Attribute unlock_attr{};
                    unlock_attr.def = 400u;
                    const uint32_t val = 0xFFFFFFFFu;
                    unlock_attr.value_bytes.assign(reinterpret_cast<const char *>(&val), 4);
                    unlock_attr.type = Econ_Item_Attribute::ATTR_TYPE_INT;
                    item.attributes.push_back(unlock_attr);
                }
                {
                    const uint32 msg_type_so = ESOMsg::k_ESOMsg_Update | GBE_kProtoMask;
                    std::string so_message = host_.build_gc_protomsg_header(msg_type_so);
                    CMsgSOSingleObject so_msg;
                    so_msg.set_owner(LocalSteamId64());
                    so_msg.set_type_id(1);
                    so_msg.set_object_data(host_.serialize_item_to_gcprotobuf(item, LocalSteamId()));
                    (void)so_msg.AppendToString(&so_message);
                    SendGcPacket(packet.delivery, ESOMsg::k_ESOMsg_Update, so_message);
                }
                break;
            }
        }
    }

    for (int ci = 0; ci < req_proto.consumable_item_ids_size(); ++ci) {
        const uint64 consumable_item_id = req_proto.consumable_item_ids(ci);
        if (consumable_item_id == 0)
            continue;
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->id == consumable_item_id) {
                items.erase(it);
                dirty = true;
                const uint32 msg_type_del = ESOMsg::k_ESOMsg_Destroy | GBE_kProtoMask;
                std::string del_message = host_.build_gc_protomsg_header(msg_type_del);
                CMsgSOSingleObject del_msg;
                del_msg.set_owner(LocalSteamId64());
                del_msg.set_type_id(1);
                CSOEconItem del_proto_item;
                del_proto_item.set_id(consumable_item_id);
                del_msg.set_object_data(del_proto_item.SerializeAsString());
                (void)del_msg.AppendToString(&del_message);
                SendGcPacket(packet.delivery, ESOMsg::k_ESOMsg_Destroy, del_message);
                break;
            }
        }
    }

    if (dirty) {
        host_.save_items_to_file();
    }

    gamecoordinator::dota::CMsgClientToGCUnlockItemStyleResponse resp_proto;
    resp_proto.set_response(0);
    if (unlock_item_id != 0)
        resp_proto.set_item_id(unlock_item_id);
    if (unlock_style_index < 32u)
        resp_proto.set_style_index(unlock_style_index);

    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        GBE_kDotaUnlockItemStyleResponse, packet.has_source_job, packet.source_job_id, resp_proto.SerializeAsString(), response_message);
    SendGcPacket(packet.delivery, GBE_kDotaUnlockItemStyleResponse, response_message);
    return true;
}

bool DotaGcCoordinator::HandleSetItemStyleRequest(const gc::GcDecodedPacket &packet)
{
    auto &items = host_.mutable_items();
    gamecoordinator::dota::CMsgClientToGCSetItemStyle req_proto;
    (void)req_proto.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()));

    const uint64 style_item_id = req_proto.item_id();
    const uint32 style_index = req_proto.has_style_index() ? req_proto.style_index() : 255u;

    bool found = false;
    if (style_item_id != 0 && style_index < 255u) {
        const DotaLobbyState lobby = CurrentLobby();
        for (Econ_Item &item : items) {
            if (item.id != style_item_id)
                continue;
            item.style = static_cast<uint8>(style_index);
            found = true;

            host_.notify_item_updated(LocalSteamId(), item);

            if (!is_server_) {
                DotaGcCoordinator *server_dota = PeerCoordinator();
                if (server_dota && server_dota->HasActiveServerLobby(lobby.lobby_id)) {
                    const CSteamID local_sid = LocalSteamId();
                    GetDotaSessionHub().ClearHostWearableOneShots();
                    server_dota->ResetHostShowcaseEquipPushed();

                    std::vector<Econ_Item> equipped_snapshot;
                    for (const Econ_Item &it : items) {
                        if (!it.equip_states.empty())
                            equipped_snapshot.push_back(it);
                    }
                    server_dota->host().set_items_for_user(local_sid, equipped_snapshot);
                    GBE_PushDotaPlayerEquippedItemsCacheToGC(&server_dota->host(), local_sid, equipped_snapshot, true, "set_item_style_forward");
                    server_dota->host().request_wearable_respawn(local_sid, 0.1);
                    server_dota->host().request_wearable_respawn(local_sid, 1.5);
                    host_.request_wearable_respawn(local_sid, 0.1);
                    host_.request_wearable_respawn(local_sid, 1.5);
                } else if (!item.equip_states.empty()) {
                    BroadcastEquippedItemsToGameservers("2577_set_item_style", lobby.match_id);
                }
            }
            break;
        }
        if (found)
            host_.save_items_to_file();
    }

    gamecoordinator::dota::CMsgClientToGCSetItemStyleResponse resp_proto;
    resp_proto.set_response(0);
    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        GBE_kDotaSetItemStyleResponse, packet.has_source_job, packet.source_job_id, resp_proto.SerializeAsString(), response_message);
    SendGcPacket(packet.delivery, GBE_kDotaSetItemStyleResponse, response_message);
    return true;
}

bool DotaGcCoordinator::HandleEquipItemsRequest(const gc::GcDecodedPacket &packet)
{
    auto &items = host_.mutable_items();
    gamecoordinator::dota::CMsgClientToGCEquipItems req_proto;
    if (!req_proto.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()))) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed parsing 2569 CMsgClientToGCEquipItems len=%zu", packet.body.size());
        return false;
    }

    std::unordered_set<uint64_t> modified_item_ids;
    std::vector<uint64_t> vacated_candidates;
    std::vector<uint64_t> target_order;
    uint32 inferred_hero_id = 0u;
    bool mixed_hero_classes = false;

    for (int ei = 0; ei < req_proto.equips_size(); ++ei) {
        const auto &op = req_proto.equips(ei);
        const uint64_t item_id = op.item_id();
        const uint32_t new_class = op.new_class();
        const uint32_t new_slot = op.new_slot();
        const uint32_t style_index = op.has_style_index() ? op.style_index() : 255u;

        bool found_target = false;
        for (Econ_Item &item : items) {
            if (item_id != UINT64_MAX && item_id != 0 && item.id == item_id) {
                item.equip_states.insert_or_assign(new_class, new_slot);
                if (style_index < 255u)
                    item.style = static_cast<uint8>(style_index);
                modified_item_ids.insert(item.id);
                target_order.push_back(item.id);
                found_target = true;
            } else {
                auto it = item.equip_states.find(new_class);
                if (it == item.equip_states.end() || it->second != new_slot)
                    continue;
                item.equip_states.erase(it);
                modified_item_ids.insert(item.id);
                vacated_candidates.push_back(item.id);
            }
        }
        if ((found_target || (item_id == 0 || item_id == UINT64_MAX)) &&
            new_class > 0u && new_class < 1000u) {
            if (inferred_hero_id == 0u)
                inferred_hero_id = new_class;
            else if (inferred_hero_id != new_class)
                mixed_hero_classes = true;
        }
    }
    if (mixed_hero_classes)
        inferred_hero_id = 0u;

    // Emit unequipped/vacated items BEFORE newly equipped items so slots are vacated prior to binding.
    std::vector<uint64> ordered_modified_ids;
    {
        const std::unordered_set<uint64_t> target_set(target_order.begin(), target_order.end());
        std::unordered_set<uint64_t> emitted;
        ordered_modified_ids.reserve(modified_item_ids.size());
        for (uint64_t vid : vacated_candidates) {
            if (target_set.count(vid) == 0 && emitted.insert(vid).second)
                ordered_modified_ids.push_back(vid);
        }
        for (uint64_t tid : target_order) {
            if (modified_item_ids.count(tid) != 0 && emitted.insert(tid).second)
                ordered_modified_ids.push_back(tid);
        }
        GetDotaSessionHub().RecordLastEquipModifiedItems(inferred_hero_id, ordered_modified_ids);
    }

    const uint64_t equip_cache_version = GetDotaSessionHub().NextEquipCacheVersion();
    const CSteamID player_steam_id = LocalSteamId();
    const uint64 player_steam64 = player_steam_id.ConvertToUint64();

    std::string update_message;
    if (!ordered_modified_ids.empty()) {
        CMsgSOMultipleObjects update_msg;
        auto *owner = update_msg.mutable_owner_soid();
        owner->set_type(1u);
        owner->set_id(player_steam64);

        for (uint64 mid : ordered_modified_ids) {
            for (const Econ_Item &item : items) {
                if (item.id != mid)
                    continue;
                auto *obj = update_msg.add_objects();
                obj->set_type_id(1);
                obj->set_object_data(host_.serialize_item_to_gcprotobuf(item, player_steam_id));
                break;
            }
        }
        update_msg.set_version(equip_cache_version);
        update_msg.set_service_id(1u);

        GBE_BuildDotaZeroHeaderPayload(26u, update_msg.SerializeAsString(), update_message);
        SendGcPacket(packet.delivery, 26u, update_message);
    }

    {
        gamecoordinator::dota::CMsgClientToGCEquipItemsResponse resp_proto;
        resp_proto.set_so_cache_version_id(equip_cache_version);

        std::string response_message;
        CMsgProtoBufHeader response_protohdr;
        if (packet.has_source_job)
            response_protohdr.set_job_id_target(packet.source_job_id);
        response_protohdr.set_job_id_source(gc::kJobIdNil);
        const std::string serialized_protohdr = response_protohdr.SerializeAsString();

        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = 2570u | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = static_cast<uint32_t>(serialized_protohdr.size());
        ser_var<ProtoBufMsgHeader_t>(response_message, hdr);
        response_message.append(serialized_protohdr);
        (void)resp_proto.AppendToString(&response_message);

        SendGcPacket(packet.delivery, 2570u, response_message);
    }

    host_.save_items_to_file();

    DotaLobbyState lobby = CurrentLobby();
    if (!is_server_ && !update_message.empty()) {
        bool forwarded_to_local_server = false;
        DotaGcCoordinator *server_dota = PeerCoordinator();
        if (server_dota && server_dota->HasActiveServerLobby(lobby.lobby_id)) {
            forwarded_to_local_server = true;
            GetDotaSessionHub().ClearHostWearableOneShots();
            server_dota->ResetHostShowcaseEquipPushed();

            if (inferred_hero_id != 0u) {
                lobby = MutateAuthoritativeLobby("2569_owner_hero_inferred", [&](DotaLobbyState &s) {
                    s.owner_hero_id = inferred_hero_id;
                    for (auto &member : s.members) {
                        if (member.steam_id == player_steam64)
                            member.hero_id = inferred_hero_id;
                    }
                });
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "inferred host owner_hero_id=%u from 2569 steam64=%llu lobby_id=%llu",
                    inferred_hero_id,
                    static_cast<unsigned long long>(player_steam64),
                    static_cast<unsigned long long>(lobby.lobby_id));
            }

            std::vector<Econ_Item> equipped_snapshot;
            for (const Econ_Item &item : items) {
                if (!item.equip_states.empty())
                    equipped_snapshot.push_back(item);
            }
            server_dota->host().set_items_for_user(player_steam_id, equipped_snapshot);

            size_t server_updated_equipped_count = 0;
            size_t server_update26_size = 0;
            if (equipped_snapshot.empty()) {
                std::string unsub_message;
                GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(1u, player_steam64, unsub_message);
                server_dota->host().push_incoming_immediate(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, unsub_message);
            } else {
                GBE_PushDotaPlayerEquippedItemsCacheToGC(
                    &server_dota->host(), player_steam_id, equipped_snapshot, true, "equip_forward_host_resubscribe_server");

                // Push a strictly monotonically newer SOUpdateMultiple(26) containing ALL modified items
                // (unequipped old items FIRST with cleared equipped_state, then newly equipped items SECOND).
                // On a listen server, SERVER_GC's CacheSubscribed(24) for the host can be skipped as [in cache],
                // so SERVER_GC relies on emsg=26 to clear replaced sets (e.g. Set A -> B -> C -> D) in-place!
                CMsgSOMultipleObjects server_update_msg;
                auto *srv_owner = server_update_msg.mutable_owner_soid();
                srv_owner->set_type(1u);
                srv_owner->set_id(player_steam64);
                for (uint64 mid : ordered_modified_ids) {
                    for (const Econ_Item &item : items) {
                        if (item.id != mid)
                            continue;
                        auto *obj = server_update_msg.add_objects();
                        obj->set_type_id(1);
                        obj->set_object_data(host_.serialize_item_to_gcprotobuf(item, player_steam_id));
                        ++server_updated_equipped_count;
                        break;
                    }
                }
                if (server_updated_equipped_count > 0) {
                    server_update_msg.set_version(GetDotaSessionHub().NextEquipCacheVersion());
                    server_update_msg.set_service_id(1u);
                    std::string server_update_payload;
                    GBE_BuildDotaZeroHeaderPayload(26u, server_update_msg.SerializeAsString(), server_update_payload);
                    server_update26_size = server_update_payload.size();
                    server_dota->host().push_incoming_immediate(26u | GBE_kProtoMask, server_update_payload);
                }
            }

            server_dota->host().request_wearable_respawn(player_steam_id, 0.1);
            server_dota->host().request_wearable_respawn(player_steam_id, 1.5);
            host_.request_wearable_respawn(player_steam_id, 0.1);
            host_.request_wearable_respawn(player_steam_id, 1.5);

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "forwarded equip in-process to local server GC + queued dual 1029 (skipped loopback broadcast): equipped_total=%zu equipped_modified=%zu emsg26_size=%zu lobby_id=%llu hero_id=%u",
                equipped_snapshot.size(),
                server_updated_equipped_count,
                server_update26_size,
                static_cast<unsigned long long>(lobby.lobby_id),
                lobby.owner_hero_id);
        }

        if (!forwarded_to_local_server) {
            BroadcastEquippedItemsToGameservers("2569_equip_items", lobby.match_id, /*send_empty=*/true);
        }
    }

    if (!is_server_ && lobby.active && lobby.lobby_id != 0 &&
        lobby.state == 2u && lobby.game_state >= 2u &&
        private_lobby_snapshot_replayed_) {
        private_lobby_snapshot_replayed_ = false;
        MaybeReplayCurrentPrivateLobbySnapshot("equip_items_refresh");
    }

    return true;
}

bool DotaGcCoordinator::HandleClaimEventActionRequest(const gc::GcDecodedPacket &packet)
{
    gamecoordinator::dota::CMsgDOTAClaimEventAction req_proto;
    (void)req_proto.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()));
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
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        8210u, packet.has_source_job, packet.source_job_id, resp_proto.SerializeAsString(), claim_response);
    SendGcPacket(packet.delivery, 8210u, claim_response);
    return true;
}

bool DotaGcCoordinator::HandleStorePurchaseInitRequest(const gc::GcDecodedPacket &packet)
{
    static constexpr uint32_t kMaxStorePurchaseQuantity = 64u;

    gamecoordinator::dota::CGCStorePurchaseInit purchase_req;
    uint32_t purchased_def = 0;
    uint32_t purchased_qty = 1;
    if (purchase_req.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()))) {
        for (int li = 0; li < purchase_req.line_items_size(); ++li) {
            const auto &item_line = purchase_req.line_items(li);
            if (item_line.has_item_def_id() && item_line.item_def_id() != 0) {
                purchased_def = item_line.item_def_id();
                if (item_line.has_quantity() && item_line.quantity() > 0) {
                    purchased_qty = std::min<uint32_t>(item_line.quantity(), kMaxStorePurchaseQuantity);
                }
                break;
            }
        }
    }

    if (purchased_def == 0)
        return true;

    const CSteamID player_sid = LocalSteamId();
    auto send_fn = [this](const gc::GcDeliveryContext &d, uint32 emsg, const std::string &payload) {
        return SendGcPacket(d, emsg, payload);
    };

    std::vector<uint64_t> granted_ids;
    granted_ids.reserve(purchased_qty);
    for (uint32_t qi = 0; qi < purchased_qty; ++qi) {
        granted_ids.push_back(GrantRuntimeDotaItem(
            host_, *this, packet.delivery, player_sid, purchased_def, 2u, econ::kDotaStoreGrantIdPrefix, send_fn));
    }
    host_.save_items_to_file();

    gamecoordinator::dota::CGCStorePurchaseInitResponse resp_proto;
    resp_proto.set_result(1);
    resp_proto.set_txn_id(static_cast<uint64_t>(0xBEEF0000u) | purchased_def);
    for (uint64_t gid : granted_ids) {
        resp_proto.add_item_ids(gid);
    }

    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        2511u, packet.has_source_job, packet.source_job_id, resp_proto.SerializeAsString(), response_message);
    SendGcPacket(packet.delivery, 2511u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleRequestCrateItemsRequest(const gc::GcDecodedPacket &packet)
{
    gamecoordinator::dota::CMsgGCRequestCrateItems crate_req;
    (void)crate_req.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()));
    const uint32 crate_def = crate_req.crate_item_def();

    gamecoordinator::dota::CMsgGCRequestCrateItemsResponse crate_resp;
    crate_resp.set_response(0u);
    const auto &loot_data = GetDotaSessionHub().GetVpkLootData();
    auto tll_it = loot_data.treasure_to_loot_list.find(crate_def);
    if (tll_it != loot_data.treasure_to_loot_list.end()) {
        auto ll_it = loot_data.loot_lists.find(tll_it->second);
        if (ll_it != loot_data.loot_lists.end()) {
            for (const auto &entry_name : ll_it->second) {
                auto def_it = loot_data.name_to_def.find(entry_name);
                if (def_it != loot_data.name_to_def.end())
                    crate_resp.add_item_defs(def_it->second);
            }
        }
    }

    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        1093u, packet.has_source_job, packet.source_job_id, crate_resp.SerializeAsString(), response_message);
    SendGcPacket(packet.delivery, 1093u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleUseItemRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();
    uint64 use_item_id = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), use_item_id);

    uint32 item_def = 0;
    for (const auto &inv_item : host_.get_items()) {
        if (inv_item.id == use_item_id) {
            item_def = inv_item.def;
            break;
        }
    }

    uint32 granted_def = 0;
    std::string resolved_loot_list;
    const auto &loot_data = GetDotaSessionHub().GetVpkLootData();
    auto tll_it = loot_data.treasure_to_loot_list.find(item_def);
    if (tll_it != loot_data.treasure_to_loot_list.end()) {
        resolved_loot_list = tll_it->second;
    } else {
        auto tool_it = loot_data.tool_to_loot_list.find(item_def);
        if (tool_it != loot_data.tool_to_loot_list.end())
            resolved_loot_list = tool_it->second;
    }
    if (!resolved_loot_list.empty()) {
        auto ll_it = loot_data.loot_lists.find(resolved_loot_list);
        if (ll_it != loot_data.loot_lists.end() && !ll_it->second.empty()) {
            const size_t idx = PickRandomLootIndex(ll_it->second.size());
            auto def_it = loot_data.name_to_def.find(ll_it->second[idx]);
            if (def_it != loot_data.name_to_def.end())
                granted_def = def_it->second;
        }
    }

    if (granted_def != 0) {
        auto send_fn = [this](const gc::GcDeliveryContext &d, uint32 emsg, const std::string &payload) {
            return SendGcPacket(d, emsg, payload);
        };
        (void)GrantRuntimeDotaItem(
            host_, *this, packet.delivery, LocalSteamId(), granted_def, 8u, econ::kDotaUseItemGrantIdPrefix, send_fn);
        host_.save_items_to_file();
    }

    std::string resp_body;
    GBE_AppendProtoVarIntField(resp_body, 1u, granted_def != 0 ? 4u : 0u);
    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(1026u, packet.has_source_job, packet.source_job_id, resp_body, response_message);
    SendGcPacket(packet.delivery, 1026u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleUnlockCrateRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();
    uint64 crate_item_id = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), crate_item_id);

    uint32 crate_def = 0;
    for (const auto &inv_item : host_.get_items()) {
        if (inv_item.id == crate_item_id) {
            crate_def = inv_item.def;
            break;
        }
    }

    std::vector<uint32> granted_defs;
    const auto &loot_data = GetDotaSessionHub().GetVpkLootData();
    auto tll_it = loot_data.treasure_to_loot_list.find(crate_def);
    if (tll_it != loot_data.treasure_to_loot_list.end()) {
        auto ll_it = loot_data.loot_lists.find(tll_it->second);
        if (ll_it != loot_data.loot_lists.end() && !ll_it->second.empty()) {
            const size_t idx = PickRandomLootIndex(ll_it->second.size());
            auto def_it = loot_data.name_to_def.find(ll_it->second[idx]);
            if (def_it != loot_data.name_to_def.end())
                granted_defs.push_back(def_it->second);
        }
    }

    if (!granted_defs.empty()) {
        auto send_fn = [this](const gc::GcDeliveryContext &d, uint32 emsg, const std::string &payload) {
            return SendGcPacket(d, emsg, payload);
        };
        for (uint32 gdef : granted_defs) {
            (void)GrantRuntimeDotaItem(
                host_, *this, packet.delivery, LocalSteamId(), gdef, 8u, econ::kDotaCrateGrantIdPrefix, send_fn);
        }
        host_.save_items_to_file();
    }

    std::string resp_body;
    GBE_AppendProtoVarIntField(resp_body, 1u, 0u);
    for (uint32 gdef : granted_defs) {
        std::string item_sub;
        GBE_AppendProtoVarIntField(item_sub, 2u, gdef);
        GBE_AppendProtoBytesField(resp_body, 2u, item_sub);
    }
    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(2575u, packet.has_source_job, packet.source_job_id, resp_body, response_message);
    SendGcPacket(packet.delivery, 2575u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleUnpackBundleRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();
    uint64 bundle_item_id = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), bundle_item_id);

    uint32 bundle_def = 0;
    for (const auto &inv_item : host_.get_items()) {
        if (inv_item.id == bundle_item_id) {
            bundle_def = inv_item.def;
            break;
        }
    }

    std::vector<uint32> granted_defs;
    const auto &loot_data = GetDotaSessionHub().GetVpkLootData();
    auto bc_it = loot_data.bundle_contents.find(bundle_def);
    if (bc_it != loot_data.bundle_contents.end()) {
        for (const auto &item_name : bc_it->second) {
            auto def_it = loot_data.name_to_def.find(item_name);
            if (def_it != loot_data.name_to_def.end())
                granted_defs.push_back(def_it->second);
        }
    }

    if (!granted_defs.empty()) {
        auto send_fn = [this](const gc::GcDeliveryContext &d, uint32 emsg, const std::string &payload) {
            return SendGcPacket(d, emsg, payload);
        };
        for (uint32 gdef : granted_defs) {
            (void)GrantRuntimeDotaItem(
                host_, *this, packet.delivery, LocalSteamId(), gdef, 8u, econ::kDotaBundleGrantIdPrefix, send_fn);
        }
        host_.save_items_to_file();
    }

    std::string resp_body;
    GBE_AppendProtoVarIntField(resp_body, 2u, 0u);
    for (uint32 gdef : granted_defs) {
        GBE_AppendProtoVarIntField(resp_body, 3u, gdef);
    }
    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(2567u, packet.has_source_job, packet.source_job_id, resp_body, response_message);
    SendGcPacket(packet.delivery, 2567u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleClaimEventActionV2Request(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();
    uint32 claim_action_id = 0;
    GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), claim_action_id);

    std::string action_results;
    GBE_AppendProtoVarIntField(action_results, 1u, 0u);
    std::string reward_data;
    GBE_AppendProtoVarIntField(reward_data, 1u, 0u);
    GBE_AppendProtoVarIntField(reward_data, 2u, 0u);
    GBE_AppendProtoVarIntField(reward_data, 3u, 0u);
    GBE_AppendProtoVarIntField(reward_data, 5u, claim_action_id);
    GBE_AppendProtoBytesField(action_results, 2u, reward_data);
    GBE_AppendProtoVarIntField(action_results, 3u, claim_action_id);

    std::string resp_body;
    GBE_AppendProtoBytesField(resp_body, 1u, action_results);
    std::string response_message;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(8261u, packet.has_source_job, packet.source_job_id, resp_body, response_message);
    SendGcPacket(packet.delivery, 8261u, response_message);
    return true;
}

} // namespace dota
} // namespace gbe
