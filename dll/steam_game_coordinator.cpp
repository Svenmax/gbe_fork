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

#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_msg_headers.h"
#include "gc_common/gc_wire_envelope.h"
#include "dota2/dota_gc_coordinator.h"
#include "dota2/econ_item_persistence_policy.h"
#include "gc_csgo/csgo_gc_coordinator.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <tf2/tf_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

namespace {

constexpr uint32 kAppIdDota2 = 570u;
constexpr uint32 kAppIdCsgo  = 730u;

void GcDebugLog(const char *scope, const char *fmt, ...)
{
    const char *log_scope = scope ? scope : "GC";
    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, log_scope))
        return;

    va_list args;
    va_start(args, fmt);
    ::gbe::diag::LogV(::gbe::diag::Level::Debug, nullptr, nullptr, log_scope, fmt, args);
    va_end(args);
}

void PostGcMessageAvailableCallback(SteamCallBacks *primary_callbacks, bool is_server_gc, uint32 message_size)
{
    GCMessageAvailable_t data{};
    data.m_nMessageSize = message_size;
    if (primary_callbacks) {
        primary_callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
    }

    // Source / Source 2 `gcsdk::CGCClient` constructs `m_CallbackGCMessageAvailable` via `STEAM_CALLBACK`
    // (`bGameserver = false`) before `CGCClient::BInit` sets `k_ECallbackFlagsGameServer`, so Listen Server
    // `server.dll`'s `OnGCMessageAvailable` listener resides in `callbacks_client` rather than `callbacks_server`.
    // Mirroring server GC notifications to `callbacks_client` (deduplicated per frame) wakes `server.dll`
    // immediately instead of stalling 10-15s in `DOTA_GAMERULES_STATE_INIT` (`bIsPreloading=1`).
    if (is_server_gc) {
        Steam_Client *sc = get_steam_client();
        if (sc && sc->callbacks_client && sc->callbacks_client != primary_callbacks && sc->IsUserLogIn()) {
            sc->callbacks_client->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0, true);
        }
    }
}

bool ShouldTraceGcProtoBoundary(uint32 masked_emsg) noexcept
{
    switch (masked_emsg) {
        case 24u:
        case 4005u:
        case 4511u:
        case 7034u:
        case 7450u:
        case 7451u:
            return true;
        default:
            return false;
    }
}

void LogGcProtoBoundary(const char *scope, const char *direction, const void *self, bool is_server, uint32 masked_emsg, const void *data, uint32 size)
{
    if (!scope || !direction || !data || size < sizeof(ProtoBufMsgHeader_t) || !ShouldTraceGcProtoBoundary(masked_emsg))
        return;

    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, scope))
        return;

    const auto *bytes = static_cast<const uint8 *>(data);
    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));
    CMsgProtoBufHeader protohdr;
    if (hdr.m_cubProtoBufExtHdr > size - sizeof(hdr) ||
        !protohdr.ParseFromArray(bytes + sizeof(hdr), static_cast<int>(hdr.m_cubProtoBufExtHdr))) {
        GcDebugLog(scope, "%s this=%p is_server=%u emsg=%u size=%u parse=0", direction, self, is_server ? 1u : 0u, masked_emsg, size);
        return;
    }
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    GcDebugLog(
        scope,
        "%s this=%p is_server=%u emsg=%u size=%u ext=%u body=%zu has_job_src=%u job_src=%llu has_job_tgt=%u job_tgt=%llu client_steam_id=%llu session=%d app_id=%u",
        direction,
        self,
        is_server ? 1u : 0u,
        masked_emsg,
        size,
        hdr.m_cubProtoBufExtHdr,
        static_cast<size_t>(size - body_offset),
        protohdr.has_job_id_source() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_source() ? protohdr.job_id_source() : 0ull),
        protohdr.has_job_id_target() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_target() ? protohdr.job_id_target() : 0ull),
        static_cast<unsigned long long>(protohdr.has_client_steam_id() ? protohdr.client_steam_id() : 0ull),
        protohdr.has_client_session_id() ? protohdr.client_session_id() : 0,
        protohdr.has_source_app_id() ? protohdr.source_app_id() : 0u);
}

} // namespace

bool Steam_Game_Coordinator::gc_enabled()
{
    if (gc_profile == GC_PROFILE_DOTA2)
        return settings && settings->get_local_game_id().AppID() == kAppIdDota2;
    if (gc_profile == GC_PROFILE_CSGO)
        return settings && settings->get_local_game_id().AppID() == kAppIdCsgo;

    return (gc_version >= GC_MIN_VERSION && gc_profile != GC_PROFILE_INVALID);
}

Steam_User_Items *Steam_Game_Coordinator::client_items()
{
    return get_steam_client()->steam_user_items;
}

Steam_GameServer_Items *Steam_Game_Coordinator::server_items()
{
    return get_steam_client()->steam_gameserver_items;
}

void Steam_Game_Coordinator::parse_gc_config()
{
    gc_profile = GC_PROFILE_INVALID;
    gc_version = 0;

    std::string file_path = Local_Storage::get_game_settings_path() + gc_config_file;
    nlohmann::json gc_json;
    if (!local_storage->load_json(file_path, gc_json)) {
        const uint32 app_id = settings->get_local_game_id().AppID();
        if (app_id == kAppIdDota2) {
            gc_profile = GC_PROFILE_DOTA2;
            GcDebugLog("GC_CONFIG", "auto-enabled Dota2 GC profile for app %u", app_id);
        } else if (app_id == kAppIdCsgo) {
            gc_profile = GC_PROFILE_CSGO;
            GcDebugLog("GC_CONFIG", "auto-enabled CSGO GC profile for app %u", app_id);
        }
        return;
    }

    try {
        std::string gc_profile_name = gc_json.value("gc_profile", std::string());
        std::transform(gc_profile_name.begin(), gc_profile_name.end(), gc_profile_name.begin(),
            [](auto c) { return std::tolower(c); });
        if (gc_profile_name == "tf2") {
            gc_profile = GC_PROFILE_TF2;
        } else if (gc_profile_name == "dota2" || gc_profile_name == "dota") {
            gc_profile = GC_PROFILE_DOTA2;
        } else if (gc_profile_name == "csgo" || gc_profile_name == "cs2") {
            gc_profile = GC_PROFILE_CSGO;
        } else if (gc_profile_name == "portal2") {
            gc_profile = GC_PROFILE_TF2;
            is_portal2 = true;
        } else {
            gc_profile = GC_PROFILE_INVALID;
        }

        gc_version = gc_json.value("gc_version", 0);
    } catch (std::exception &e) {
        const char *errorMessage = e.what();
        PRINT_DEBUG("error parsing GC config: %s", errorMessage);
        gc_version = 0;
        gc_profile = GC_PROFILE_INVALID;
    }

    if (gc_profile == GC_PROFILE_INVALID) {
        const uint32 app_id = settings->get_local_game_id().AppID();
        if (app_id == kAppIdDota2) {
            gc_profile = GC_PROFILE_DOTA2;
            GcDebugLog("GC_CONFIG", "fell back to Dota2 GC profile for app %u", app_id);
        } else if (app_id == kAppIdCsgo) {
            gc_profile = GC_PROFILE_CSGO;
            GcDebugLog("GC_CONFIG", "fell back to CSGO GC profile for app %u", app_id);
        }
    }
}

bool Steam_Game_Coordinator::is_welcome_message(const GC_Message &message)
{
    uint32 msg_type = message.msg_type & (~protobuf_mask);
    return (msg_type == 4004 || msg_type == 4005);
}

void Steam_Game_Coordinator::apply_ready_hook(GC_Message &message)
{
    if (!message.on_ready)
        return;

    auto hook = std::move(message.on_ready);
    message.on_ready = {};
    hook();
}

void Steam_Game_Coordinator::push_incoming(uint32 msg_type, const std::string &message, double delay, std::function<void()> on_ready)
{
    PRINT_DEBUG("%u %.2f", msg_type, delay);

    GC_Message new_item;
    new_item.msg_type = msg_type;
    new_item.msg_body = message;
    new_item.created = std::chrono::high_resolution_clock::now();
    new_item.post_in = delay;
    new_item.sequence = ++pending_message_sequence;
    new_item.on_ready = std::move(on_ready);
    const bool has_hook = static_cast<bool>(new_item.on_ready);
    pending_messages.push_back(std::move(new_item));

    GcDebugLog(
        "GC_CALLBACK",
        "queued delayed msg=%u this=%p delay=%.3f pending_size=%zu incoming_size=%zu has_ready_hook=%u",
        gbe::gc::MaskEMsg(msg_type),
        static_cast<void *>(this),
        delay,
        pending_messages.size(),
        incoming_messages.size(),
        has_hook ? 1u : 0u
    );
}

void Steam_Game_Coordinator::push_incoming_now(uint32 msg_type, const std::string &message, std::function<void()> on_ready,
                                               std::function<void()> on_retrieved)
{
    GC_Message new_item;
    new_item.msg_type = msg_type;
    new_item.msg_body = message;
    new_item.created = std::chrono::high_resolution_clock::now();
    new_item.on_retrieved = std::move(on_retrieved);
    new_item.post_in = 0.0;
    new_item.sequence = ++pending_message_sequence;
    new_item.on_ready = std::move(on_ready);
    const bool has_hook = static_cast<bool>(new_item.on_ready);
    apply_ready_hook(new_item);
    incoming_messages.push(std::move(new_item));

    PostGcMessageAvailableCallback(callbacks, is_server, static_cast<uint32>(message.size()));

    GcDebugLog(
        "GC_CALLBACK",
        "queued msg=%u this=%p size=%u queue_size=%zu pending_size=%zu has_ready_hook=%u and posted GCMessageAvailable_t",
        gbe::gc::MaskEMsg(msg_type),
        static_cast<void *>(this),
        static_cast<uint32>(message.size()),
        incoming_messages.size(),
        pending_messages.size(),
        has_hook ? 1u : 0u
    );
}

void Steam_Game_Coordinator::clear_message_queues()
{
    pending_messages.clear();
    std::queue<GC_Message> empty_messages;
    incoming_messages.swap(empty_messages);
    pending_message_sequence = 0;
}

std::pair<size_t, size_t> Steam_Game_Coordinator::discard_queued_messages_if(const std::function<bool(uint32 masked_emsg)> &pred)
{
    size_t removed_pending = 0;
    for (auto it = pending_messages.begin(); it != pending_messages.end();) {
        if (pred(gbe::gc::MaskEMsg(it->msg_type))) {
            it = pending_messages.erase(it);
            ++removed_pending;
        } else {
            ++it;
        }
    }

    size_t removed_incoming = 0;
    std::queue<GC_Message> filtered_incoming;
    while (!incoming_messages.empty()) {
        GC_Message queued = std::move(incoming_messages.front());
        incoming_messages.pop();
        if (pred(gbe::gc::MaskEMsg(queued.msg_type))) {
            ++removed_incoming;
            continue;
        }
        filtered_incoming.push(std::move(queued));
    }
    incoming_messages.swap(filtered_incoming);

    return {removed_pending, removed_incoming};
}

bool Steam_Game_Coordinator::has_queued_incoming_emsg(uint32 masked_emsg) const
{
    std::queue<GC_Message> copy = incoming_messages;
    while (!copy.empty()) {
        if (gbe::gc::MaskEMsg(copy.front().msg_type) == masked_emsg)
            return true;
        copy.pop();
    }
    return false;
}

bool Steam_Game_Coordinator::peek_front_incoming_message(uint32 *out_masked_emsg, uint32 *out_size) const
{
    if (incoming_messages.empty())
        return false;
    if (out_masked_emsg)
        *out_masked_emsg = gbe::gc::MaskEMsg(incoming_messages.front().msg_type);
    if (out_size)
        *out_size = static_cast<uint32>(incoming_messages.front().msg_body.size());
    return true;
}

std::string Steam_Game_Coordinator::build_msg_header(JobID_t target_job, JobID_t source_job)
{
    std::string message;
    GCMsgHdrEx_t hdr{};
    hdr.m_nHdrVersion = 1;
    hdr.m_JobIDTarget = target_job;
    hdr.m_JobIDSource = source_job;
    ser_var<GCMsgHdrEx_t>(message, hdr);
    return message.substr(sizeof(GCMsgHdr_t));
}

GCMsgHdrEx_t Steam_Game_Coordinator::parse_msg_header(const char *&p)
{
    size_t write_offset = sizeof(GCMsgHdr_t);
    size_t hdr_size = sizeof(GCMsgHdrEx_t) - write_offset;
    GCMsgHdrEx_t hdr{};
    memcpy(reinterpret_cast<char *>(&hdr) + write_offset, p, hdr_size);
    p += hdr_size;
    return hdr;
}

std::string Steam_Game_Coordinator::build_protomsg_header(uint32 msg_type, JobID_t target_job, JobID_t source_job)
{
    std::string message;
    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = msg_type;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(settings->get_local_steam_id().ConvertToUint64());
    protohdr.set_client_session_id(1);
    protohdr.set_source_app_id(settings->get_local_game_id().AppID());
    protohdr.set_job_id_source(source_job);
    protohdr.set_job_id_target(target_job);
    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());

    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    protohdr.AppendToString(&message);

    return message;
}

template <class T>
std::tuple<ProtoBufMsgHeader_t, CMsgProtoBufHeader, T, bool> Steam_Game_Coordinator::parse_protomsg(const void *input, uint32 input_size)
{
    const char *p = reinterpret_cast<const char *>(input);
    const char *end = p + input_size;

    ProtoBufMsgHeader_t hdr{};
    CMsgProtoBufHeader protohdr;
    T protomsg;

    if (input_size < sizeof(ProtoBufMsgHeader_t))
        return { hdr, protohdr, protomsg, false };

    hdr = deser_var<ProtoBufMsgHeader_t>(p);

    if (hdr.m_cubProtoBufExtHdr > input_size - sizeof(ProtoBufMsgHeader_t))
        return { hdr, protohdr, protomsg, false };

    if (!protohdr.ParseFromArray(p, static_cast<int>(hdr.m_cubProtoBufExtHdr)))
        return { hdr, protohdr, protomsg, false };

    p += hdr.m_cubProtoBufExtHdr;

    int protomsg_size = static_cast<int>(end - p);
    if (!protomsg.ParseFromArray(p, protomsg_size))
        return { hdr, protohdr, protomsg, false };

    return { hdr, protohdr, protomsg, true };
}

uint64 Steam_Game_Coordinator::item_id_local_to_network(uint64 item_id)
{
    if (item_id == 0)
        return 0;

    uint32 account_id = settings->get_local_steam_id().GetAccountID();

    if (settings->use_32bit_inventory_item_ids) {
        item_id <<= 20ull;
        item_id |= static_cast<uint64>(account_id) & 0x000FFFFFull;
    } else {
        item_id <<= 32ull;
        item_id |= static_cast<uint64>(account_id);
    }

    return item_id;
}

uint64 Steam_Game_Coordinator::item_id_network_to_local(uint64 item_id)
{
    if (settings->use_32bit_inventory_item_ids) {
        item_id >>= 20ull;
    } else {
        item_id >>= 32ull;
    }

    return item_id;
}

std::string Steam_Game_Coordinator::item_to_gcstruct(const Econ_Item &item, CSteamID steam_id)
{
    std::string message;

    ser_var<uint64>(message, item.id);
    ser_var<uint32>(message, steam_id.GetAccountID());
    ser_var<uint16>(message, item.def);
    ser_var<uint8>(message, item.level);
    ser_var<uint8>(message, item.quality);
    ser_var<uint32>(message, item.inv_pos);
    ser_var<uint32>(message, item.quantity);

    if (gc_version >= 20100428) {
        ser_varstring(message, item.custom_name);

        if (gc_version >= 20100930) {
            ser_var<uint8>(message, item.flags);

            if (gc_version >= 20101027) {
                ser_var<uint8>(message, item.origin);
                ser_varstring(message, item.custom_desc);
                ser_var<bool>(message, item.in_use);
            }
        }
    }

    ser_var<uint16>(message, static_cast<uint16>(item.attributes.size()));

    for (const Econ_Item_Attribute &attr : item.attributes) {
        ser_var<uint16>(message, attr.def);
        ser_var<float>(message, attr.value);
    }

    if (gc_version >= 20101217) {
        ser_var<uint64>(message, item.original_id);
    }

    return message;
}

std::string Steam_Game_Coordinator::item_to_gcprotobuf(const Econ_Item &item, CSteamID steam_id)
{
    CSOEconItem proto_item;
    proto_item.set_id(item.id);
    proto_item.set_account_id(steam_id.GetAccountID());
    proto_item.set_inventory(item.inv_pos);
    proto_item.set_def_index(item.def);
    proto_item.set_quantity(item.quantity);
    proto_item.set_level(item.level);
    proto_item.set_quality(item.quality);
    proto_item.set_flags(item.flags);
    proto_item.set_origin(item.origin);

    if (!item.custom_name.empty())
        proto_item.set_custom_name(item.custom_name);

    if (!item.custom_desc.empty())
        proto_item.set_custom_desc(item.custom_desc);

    proto_item.set_in_use(item.in_use);
    proto_item.set_style(item.style);
    proto_item.set_original_id(item.original_id);

    // Official Dota 2 CSOEconItem wire never emits TF2 contains_equipped_state / _v2 (fields 17/19).
    if (gc_profile != GC_PROFILE_DOTA2 && !item.equip_states.empty()) {
        proto_item.set_contains_equipped_state(true);
        proto_item.set_contains_equipped_state_v2(true);
    }

    for (const auto &[class_id, slot_id] : item.equip_states) {
        auto proto_equip = proto_item.add_equipped_state();
        proto_equip->set_new_class(class_id);
        proto_equip->set_new_slot(slot_id);
    }

    for (const Econ_Item_Attribute &attr : item.attributes) {
        auto proto_attr = proto_item.add_attribute();
        proto_attr->set_def_index(attr.def);
        if (!is_portal2 && !attr.value_bytes.empty()) {
            proto_attr->set_value_bytes(attr.value_bytes);
        } else if (gc_version < 20130319 || is_portal2) {
            uint32 value;
            memcpy(&value, &attr.value, sizeof(uint32));
            proto_attr->set_value(value);
        } else {
            proto_attr->set_value_bytes(attr.value_bytes);
        }
    }

    return proto_item.SerializeAsString();
}

void Steam_Game_Coordinator::handle_set_item_pos(const void *input, uint32 input_size)
{
    if (is_server || input_size < 30)
        return;

    const char *p = reinterpret_cast<const char *>(input);
    GCMsgHdrEx_t hdr = parse_msg_header(p);
    uint64 item_id = deser_var<uint64>(p);
    uint32 inv_pos = deser_var<uint32>(p);
    PRINT_DEBUG("%llu %u", item_id, inv_pos);

    if (const Econ_Item *item = set_item_pos(item_id, inv_pos, true)) {
        callback_item_updated(settings->get_local_steam_id(), *item);
    }
}

void Steam_Game_Coordinator::handle_delete_item(const void *input, uint32 input_size)
{
    if (is_server || input_size < 26)
        return;

    const char *p = reinterpret_cast<const char *>(input);
    GCMsgHdrEx_t hdr = parse_msg_header(p);
    uint64 item_id = deser_var<uint64>(p);
    PRINT_DEBUG("%llu", item_id);

    if (delete_item(item_id, true)) {
        callback_item_deleted(settings->get_local_steam_id(), item_id);
    }
}

void Steam_Game_Coordinator::handle_motd_request(const void *input, uint32 input_size)
{
    if (is_server || input_size < 24)
        return;

    const char *p = reinterpret_cast<const char *>(input);
    GCMsgHdrEx_t hdr = parse_msg_header(p);
    uint32 last_req_time = deser_var<uint32>(p);
    uint16 language = deser_var<uint16>(p);
    PRINT_DEBUG("%u %u", last_req_time, language);

    uint32 msg_type = EGCItemMsg::k_EMsgGCMOTDRequestResponse;
    std::string message = build_msg_header();
    uint16 num_entries = 0;
    ser_var<uint16>(message, num_entries);

    push_incoming(msg_type, message);
}

void Steam_Game_Coordinator::handle_respawn(const void *input, uint32 input_size)
{
    if (is_server || input_size < 19)
        return;

    auto gameserver_items_msg = new GameServer_Items_Messages();
    gameserver_items_msg->set_type(GameServer_Items_Messages::Request_Respawn);
    gameserver_items_msg->set_is_gc(true);

    Common_Message msg{};
    msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    network->sendToAllGameservers(&msg, true);
}

void Steam_Game_Coordinator::handle_set_item_style(const void *input, uint32 input_size)
{
    if (is_server || input_size < 27)
        return;

    const char *p = reinterpret_cast<const char *>(input);
    GCMsgHdrEx_t hdr = parse_msg_header(p);
    uint64 item_id = deser_var<uint64>(p);
    uint8 style = deser_var<uint8>(p);
    PRINT_DEBUG("%llu %u", item_id, style);

    for (Econ_Item &item : items) {
        if (item.id != item_id)
            continue;

        item.style = style;
        save_items_to_file();

        auto inventory_msg = new GameServer_Items_Messages::ItemUpdate();
        inventory_msg->set_id(item_id);
        inventory_msg->set_style(style);

        auto gameserver_items_msg = new GameServer_Items_Messages();
        gameserver_items_msg->set_type(GameServer_Items_Messages::Request_UpdateItem);
        gameserver_items_msg->set_is_gc(true);
        gameserver_items_msg->set_allocated_item_update(inventory_msg);

        Common_Message msg{};
        msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        network->sendToAll(&msg, true);

        callback_item_updated(settings->get_local_steam_id(), item);
        break;
    }
}

void Steam_Game_Coordinator::handle_adjust_equip_state(const void *input, uint32 input_size)
{
    if (is_server)
        return;

    auto [hdr, protohdr, protomsg, success] = parse_protomsg<CMsgAdjustItemEquippedState>(input, input_size);
    if (!success)
        return;

    uint64 item_id = protomsg.item_id();
    uint32 new_class_id = protomsg.new_class();
    uint32 new_slot_id = protomsg.new_slot();
    PRINT_DEBUG("%llu %u %u", item_id, new_class_id, new_slot_id);

    for (Econ_Item &item : items) {
        if (item_id != UINT64_MAX && item.id == item_id) {
            item.equip_states.insert_or_assign(new_class_id, new_slot_id);
        } else {
            auto it = item.equip_states.find(new_class_id);
            if (it == item.equip_states.end() || it->second != new_slot_id)
                continue;

            item.equip_states.erase(it);
        }

        auto inventory_msg = new GameServer_Items_Messages::ItemUpdate();
        inventory_msg->set_id(item.id);
        inventory_msg->set_has_equip_states(true);
        for (const auto &[class_id, slot_id] : item.equip_states) {
            auto new_state = inventory_msg->add_equip_states();
            new_state->set_class_id(class_id);
            new_state->set_slot_id(slot_id);
        }

        auto gameserver_items_msg = new GameServer_Items_Messages();
        gameserver_items_msg->set_type(GameServer_Items_Messages::Request_UpdateItem);
        gameserver_items_msg->set_is_gc(true);
        gameserver_items_msg->set_allocated_item_update(inventory_msg);

        Common_Message msg{};
        msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        network->sendToAll(&msg, true);

        callback_item_updated(settings->get_local_steam_id(), item);
    }

    save_items_to_file();
}

void Steam_Game_Coordinator::handle_set_multiple_item_pos(const void *input, uint32 input_size)
{
    if (is_server)
        return;

    auto [hdr, protohdr, protomsg, success] = parse_protomsg<CMsgSetItemPositions>(input, input_size);
    if (!success)
        return;

    for (auto &entry : protomsg.item_positions()) {
        uint64 item_id = entry.item_id();
        uint32 inv_pos = entry.position();

        if (const Econ_Item *item = set_item_pos(item_id, inv_pos, true, false)) {
            callback_item_updated(settings->get_local_steam_id(), *item);
        }
    }

    save_items_to_file();
}

void Steam_Game_Coordinator::callback_client_welcome()
{
    if (!gc_initialized)
        return;

    uint32 msg_type = EGCBaseClientMsg::k_EMsgGCClientWelcome | protobuf_mask;
    std::string message = build_protomsg_header(msg_type);

    CMsgClientWelcome protomsg;
    protomsg.set_version(0);

    protomsg.AppendToString(&message);
    push_incoming(msg_type, message);
}

void Steam_Game_Coordinator::callback_server_welcome()
{
    if (!gc_initialized)
        return;

    uint32 msg_type = EGCBaseClientMsg::k_EMsgGCServerWelcome | protobuf_mask;
    std::string message = build_protomsg_header(msg_type);

    CMsgServerWelcome protomsg;
    protomsg.set_min_allowed_version(0);
    protomsg.set_active_version(0);

    protomsg.AppendToString(&message);
    push_incoming(msg_type, message);
}

void Steam_Game_Coordinator::callback_items_received(CSteamID steam_id, const std::vector<Econ_Item> &items)
{
    if (!gc_initialized)
        return;

    if (dota_gc_ && dota_gc_->OnItemsReceived(steam_id, items))
        return;

    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheSubscribed;
        std::string message = build_msg_header();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint16 num_types = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint16>(message, num_types);

        uint32 object_type = 1;
        uint16 num_objects = static_cast<uint16>(items.size());

        ser_var<uint32>(message, object_type);
        ser_var<uint16>(message, num_objects);

        for (const Econ_Item &item : items) {
            message.append(item_to_gcstruct(item, steam_id));
        }

        push_incoming(msg_type, message);
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheSubscribed | protobuf_mask;
        std::string message = build_protomsg_header(msg_type);

        CMsgSOCacheSubscribed protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        auto objects = protomsg.add_objects();
        objects->set_type_id(1);

        for (const Econ_Item &item : items) {
            objects->add_object_data(item_to_gcprotobuf(item, steam_id));
        }

        protomsg.AppendToString(&message);
        push_incoming(msg_type, message);
    }
}

void Steam_Game_Coordinator::callback_items_removed(CSteamID steam_id)
{
    if (!gc_initialized)
        return;

    if (dota_gc_ && dota_gc_->ShouldSuppressItemsRemoved(steam_id))
        return;

    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheUnsubscribed;
        std::string message = build_msg_header();
        ser_var<uint64>(message, steam_id.ConvertToUint64());

        push_incoming(msg_type, message);
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheUnsubscribed | protobuf_mask;
        std::string message = build_protomsg_header(msg_type);

        CMsgSOCacheUnsubscribed protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());

        protomsg.AppendToString(&message);
        push_incoming(msg_type, message);
    }
}

void Steam_Game_Coordinator::callback_item_updated(CSteamID steam_id, const Econ_Item &item)
{
    if (!gc_initialized)
        return;

    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_Update;
        std::string message = build_msg_header();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint32 object_type = 1;
        uint8 num_fields = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint32>(message, object_type);
        ser_var<uint64>(message, item.id);
        ser_var<uint8>(message, num_fields);

        uint8 field_idx = 5;
        ser_var<uint8>(message, field_idx);
        ser_var<uint32>(message, item.inv_pos);

        if (gc_version >= 20101027) {
            ser_var<bool>(message, item.in_use);
        }

        push_incoming(msg_type, message);
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_Update | protobuf_mask;
        std::string message = build_protomsg_header(msg_type);

        CMsgSOSingleObject protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        protomsg.set_type_id(1);
        protomsg.set_object_data(item_to_gcprotobuf(item, steam_id));

        protomsg.AppendToString(&message);
        push_incoming(msg_type, message);
    }
}

void Steam_Game_Coordinator::callback_item_deleted(CSteamID steam_id, uint64 item_id)
{
    if (!gc_initialized)
        return;

    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_Destroy;
        std::string message = build_msg_header();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint32 object_type = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint32>(message, object_type);
        ser_var<uint64>(message, item_id);

        push_incoming(msg_type, message);
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_Destroy | protobuf_mask;
        std::string message = build_protomsg_header(msg_type);

        CMsgSOSingleObject protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        protomsg.set_type_id(1);

        CSOEconItem proto_item;
        proto_item.set_id(item_id);
        protomsg.set_object_data(proto_item.SerializeAsString());

        protomsg.AppendToString(&message);
        push_incoming(msg_type, message);
    }
}

void Steam_Game_Coordinator::callback_respawn_request(CSteamID steam_id, double delay)
{
    if (!gc_initialized)
        return;

    uint32 msg_type = EGCItemMsg::k_EMsgGCRespawnPostLoadoutChange;
    std::string message = build_msg_header();
    ser_var<uint64>(message, steam_id.ConvertToUint64());

    push_incoming(msg_type, message, delay);
}

void Steam_Game_Coordinator::steam_network_callback(void *object, Common_Message *msg)
{
    auto inst = static_cast<Steam_Game_Coordinator *>(object);
    inst->network_callback(msg);
}

void Steam_Game_Coordinator::steam_run_every_runcb(void *object)
{
    auto *steam_gamecoordinator = static_cast<Steam_Game_Coordinator *>(object);
    steam_gamecoordinator->RunCallbacks();
}

Steam_Game_Coordinator::Steam_Game_Coordinator(class Settings *settings, class Networking *network, class Local_Storage *local_storage, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb, bool is_server)
{
    this->settings = settings;
    this->network = network;
    this->local_storage = local_storage;
    this->callbacks = callbacks;
    this->run_every_runcb = run_every_runcb;
    this->is_server = is_server;

    this->network->setCallback(CALLBACK_ID_GAMESERVER_ITEMS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_FRIEND_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->run_every_runcb->add(&Steam_Game_Coordinator::steam_run_every_runcb, this);

    parse_gc_config();

    if (gc_profile == GC_PROFILE_DOTA2) {
        dota_gc_ = std::make_unique<gbe::dota::DotaGcCoordinator>(*this, settings, network, callbacks, is_server);
        GcDebugLog(
            "GC_INIT",
            "eagerly initializing Dota2 GC from constructor this=%p is_server=%u",
            static_cast<void *>(this),
            this->is_server ? 1u : 0u
        );
        initialize_gc();
    }
}

Steam_Game_Coordinator::~Steam_Game_Coordinator()
{
    this->network->rmCallback(CALLBACK_ID_GAMESERVER_ITEMS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_FRIEND_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->run_every_runcb->remove(&Steam_Game_Coordinator::steam_run_every_runcb, this);
}

void Steam_Game_Coordinator::initialize_gc()
{
    if (!gc_enabled() || gc_initialized)
        return;

    gc_initialized = true;

    if (gc_profile == GC_PROFILE_DOTA2) {
        if (!dota_gc_) {
            dota_gc_ = std::make_unique<gbe::dota::DotaGcCoordinator>(*this, settings, network, callbacks, is_server);
        }
        dota_gc_->OnInitialize();
        GcDebugLog("GC_INIT", "initialized Dota2 GC profile for app %u", settings->get_local_game_id().AppID());
        return;
    }

    if (gc_profile == GC_PROFILE_CSGO) {
        GcDebugLog("GC_INIT", "initialized CSGO GC profile for app %u", settings->get_local_game_id().AppID());
        return;
    }

    if (is_server) {
        callback_server_welcome();
    } else {
        callback_client_welcome();

        const auto &items = load_items_from_file();
        callback_items_received(settings->get_local_steam_id(), items);
    }

    if (gc_version >= 20110414) {
        delay_init = true;
    }
}

void Steam_Game_Coordinator::shutdown_gc()
{
    if (!gc_initialized)
        return;

    GcDebugLog(
        "GC_INIT",
        "shutdown GC this=%p is_server=%u profile=%u pending_size=%zu incoming_size=%zu",
        static_cast<void *>(this),
        is_server ? 1u : 0u,
        static_cast<uint32>(gc_profile),
        pending_messages.size(),
        incoming_messages.size()
    );

    items_loaded = false;
    items.clear();
    all_user_items.clear();
    pending_items_requests.clear();
    clear_message_queues();

    welcome_received = false;
    delay_init = false;
    if (dota_gc_) {
        dota_gc_->OnShutdown();
    }
    gc_initialized = false;
}

void Steam_Game_Coordinator::on_app_id_updated()
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }
    if (!gc_initialized && gc_profile == GC_PROFILE_DOTA2) {
        if (!dota_gc_) {
            dota_gc_ = std::make_unique<gbe::dota::DotaGcCoordinator>(*this, settings, network, callbacks, is_server);
        }
        initialize_gc();
    }
}

void Steam_Game_Coordinator::on_gc_interface_requested()
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }
    if (gc_profile == GC_PROFILE_DOTA2) {
        if (!dota_gc_) {
            dota_gc_ = std::make_unique<gbe::dota::DotaGcCoordinator>(*this, settings, network, callbacks, is_server);
        }
        dota_gc_->MaybePrimeServerWelcomeFromCache("gc_interface_request");
    }
}

void Steam_Game_Coordinator::post_message_available_callback(uint32 message_size)
{
    PostGcMessageAvailableCallback(callbacks, is_server, message_size);
}

const std::vector<Econ_Item> &Steam_Game_Coordinator::load_items_from_file()
{
    if (items_loaded)
        return items;

    items_loaded = true;

    nlohmann::json items_json;
    if (!local_storage->load_json_file("", items_user_file, items_json) || !items_json.is_object())
        return items;

    const char *env_unlock_disable = std::getenv("GBE_DOTA_UNLOCK_ITEMS");
    const bool dota_vpk_unlock_enabled =
        (gc_profile == GC_PROFILE_DOTA2) &&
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
        new_item.id = item_id_local_to_network(new_item.id);
        new_item.original_id = item_id_local_to_network(new_item.original_id);

        if (!check_econ_item_name(new_item.custom_name)) {
            new_item.custom_name.clear();
        }

        if (!check_econ_item_desc(new_item.custom_desc)) {
            new_item.custom_desc.clear();
        }

        if (gc_profile == GC_PROFILE_DOTA2 && is_dota_vpk_auto_local_item_id(raw_local_id)) {
            new_item.vpk_auto_injected = true;
            if (dota_vpk_unlock_enabled && !has_user_item_customizations(new_item)) {
                ++skipped_untouched_vpk_items;
                continue;
            }
        }

        items.push_back(new_item);
    }

    if (skipped_untouched_vpk_items > 0) {
        GcDebugLog(
            "GC_DOTA_ITEMS",
            "pruned %zu untouched legacy VPK items while loading items.json (kept %zu user/customized items)",
            skipped_untouched_vpk_items,
            items.size());
    }

    return items;
}

void Steam_Game_Coordinator::save_items_to_file()
{
    nlohmann::json items_json = nlohmann::json::object();

    for (const Econ_Item &item : items) {
        if (!should_persist_econ_item(item))
            continue;

        uint64 item_id = item_id_network_to_local(item.id);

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
        json_item["original_id"] = item_id_network_to_local(item.original_id);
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

    local_storage->write_json_file("", items_user_file, items_json);
}

const Econ_Item *Steam_Game_Coordinator::set_item_pos(uint64 item_id, uint32 inv_pos, bool is_gc, bool save)
{
    for (Econ_Item &item : items) {
        if (item.id != item_id)
            continue;

        item.inv_pos = inv_pos;
        if (save) {
            save_items_to_file();
        }

        auto inventory_msg = new GameServer_Items_Messages::ItemUpdate();
        inventory_msg->set_id(item_id);
        inventory_msg->set_inv_pos(inv_pos);

        auto gameserver_items_msg = new GameServer_Items_Messages();
        gameserver_items_msg->set_type(GameServer_Items_Messages::Request_UpdateItem);
        gameserver_items_msg->set_is_gc(is_gc);
        gameserver_items_msg->set_allocated_item_update(inventory_msg);

        Common_Message msg{};
        msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        network->sendToAll(&msg, true);

        return &item;
    }

    return nullptr;
}

bool Steam_Game_Coordinator::delete_item(uint64 item_id, bool is_gc)
{
    for (auto it = items.begin(); it != items.end(); it++) {
        if (it->id != item_id)
            continue;

        items.erase(it);
        save_items_to_file();

        auto delete_msg = new GameServer_Items_Messages::ItemDeletion();
        delete_msg->set_item_id(item_id);

        auto gameserver_items_msg = new GameServer_Items_Messages();
        gameserver_items_msg->set_type(GameServer_Items_Messages::Request_DeleteItem);
        gameserver_items_msg->set_is_gc(is_gc);
        gameserver_items_msg->set_allocated_item_deletion(delete_msg);

        Common_Message msg{};
        msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        network->sendToAll(&msg, true);

        return true;
    }

    return false;
}

void Steam_Game_Coordinator::request_user_items(CSteamID steam_id, SteamAPICall_t api_call, bool is_gc)
{
    RequestInventory new_request{};
    new_request.created = std::chrono::high_resolution_clock::now();
    new_request.steam_id = steam_id;
    new_request.steam_api_call = api_call;
    new_request.is_gc = is_gc;
    pending_items_requests.push_back(new_request);

    auto request_msg = new GameServer_Items_Messages::InventoryRequest();
    request_msg->set_steam_api_call(new_request.steam_api_call);

    auto gameserver_items_msg = new GameServer_Items_Messages();
    gameserver_items_msg->set_type(GameServer_Items_Messages::Request_Inventory);
    gameserver_items_msg->set_is_gc(is_gc);
    gameserver_items_msg->set_allocated_inventory_request(request_msg);

    Common_Message msg{};
    msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    msg.set_dest_id(steam_id.ConvertToUint64());
    network->sendTo(&msg, true);
}

SteamAPICall_t Steam_Game_Coordinator::find_items_request(CSteamID steam_id)
{
    auto it = std::find_if(
        pending_items_requests.begin(), pending_items_requests.end(),
        [=](const RequestInventory &item) {
            return item.steam_id == steam_id;
        }
    );

    if (it == pending_items_requests.end())
        return k_uAPICallInvalid;

    return it->steam_api_call;
}

void Steam_Game_Coordinator::remove_user_items(CSteamID steam_id)
{
    all_user_items.erase(steam_id);

    for (auto it = pending_items_requests.begin(); it != pending_items_requests.end();) {
        if (it->steam_id == steam_id) {
            it = pending_items_requests.erase(it);
        } else {
            it++;
        }
    }

    callback_items_removed(steam_id);
}

void Steam_Game_Coordinator::on_client_connected(CSteamID steam_id)
{
    if (!steam_id.BIndividualAccount())
        return;

    if (dota_gc_ && !dota_gc_->OnClientConnected(steam_id, gc_initialized))
        return;

    if (gc_initialized) {
        request_user_items(steam_id, generate_steam_api_call_id(), true);
    }
}

void Steam_Game_Coordinator::on_client_disconnected(CSteamID steam_id)
{
    if (!steam_id.BIndividualAccount())
        return;

    const bool suppress_user_item_unsubscribe = dota_gc_ && dota_gc_->OnClientDisconnected(steam_id);
    if (!suppress_user_item_unsubscribe)
        remove_user_items(steam_id);
}

EGCResults Steam_Game_Coordinator::SendMessage_( uint32 unMsgType, const void *pubData, uint32 cubData )
{
    PRINT_DEBUG("0x%08X %u len %u", unMsgType, (~protobuf_mask) & unMsgType, cubData);
    GcDebugLog("GC_SEND", "outer_emsg=%u len=%u", gbe::gc::MaskEMsg(unMsgType), cubData);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if ((unMsgType & protobuf_mask) != 0) {
        LogGcProtoBoundary(
            "GC_SEND_HEADER",
            "send",
            static_cast<const void *>(this),
            is_server,
            gbe::gc::MaskEMsg(unMsgType),
            pubData,
            cubData
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            gbe::gc::GcDecodedPacket tap_pkt{};
            if (gbe::gc::MaskEMsg(unMsgType) == gbe::gc::kEMsgClientToGC &&
                gbe::gc::DecodeWrappedClientToGcPacket(app_id, local_sid, pubData, cubData, tap_pkt)) {
                gbe::diag::RecordGcPacket(
                    gbe::diag::PacketDir::SendToGc, is_server, static_cast<const void *>(this),
                    tap_pkt.delivery.app_id, tap_pkt.inner_emsg, true,
                    tap_pkt.has_source_job, tap_pkt.source_job_id,
                    tap_pkt.body.data(), tap_pkt.body.size());
            } else if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, unMsgType, pubData, cubData, tap_pkt)) {
                gbe::diag::RecordGcPacket(
                    gbe::diag::PacketDir::SendToGc, is_server, static_cast<const void *>(this),
                    app_id, tap_pkt.inner_emsg, false,
                    tap_pkt.has_source_job, tap_pkt.source_job_id,
                    tap_pkt.body.data(), tap_pkt.body.size());
            }
        }
    }

    if (!gc_initialized && (gc_profile == GC_PROFILE_DOTA2 || gc_profile == GC_PROFILE_CSGO)) {
        GcDebugLog("GC_SEND", "initializing GC lazily for profile=%u", static_cast<uint32>(gc_profile));
        initialize_gc();
    }

    if (!gc_initialized) {
        GcDebugLog("GC_SEND", "gc not initialized, swallowing msg=%u", gbe::gc::MaskEMsg(unMsgType));
        return k_EGCResultOK;
    }

    if (dota_gc_ && dota_gc_->HandleMessage(unMsgType, pubData, cubData)) {
        GcDebugLog("GC_SEND", "handled by Dota2 GC coordinator msg=%u", gbe::gc::MaskEMsg(unMsgType));
        return k_EGCResultOK;
    }

    if (gc_profile == GC_PROFILE_CSGO && settings &&
        gbe::csgo::HandleCsgoClientMessage(
            *this, is_server, settings->get_local_game_id().AppID(),
            settings->get_local_steam_id(), unMsgType, pubData, cubData)) {
        GcDebugLog("GC_SEND", "handled by CSGO GC router msg=%u", gbe::gc::MaskEMsg(unMsgType));
        return k_EGCResultOK;
    }

    switch (unMsgType) {
        case EGCItemMsg::k_EMsgGCSetSingleItemPosition:
            PRINT_DEBUG("k_EMsgGCSetSingleItemPosition");
            handle_set_item_pos(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCDelete:
            PRINT_DEBUG("k_EMsgGCDelete");
            handle_delete_item(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCMOTDRequest:
            PRINT_DEBUG("k_EMsgGCMOTDRequest");
            handle_motd_request(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCRespawnPostLoadoutChange:
            PRINT_DEBUG("k_EMsgGCRespawnPostLoadoutChange");
            handle_respawn(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCSetItemStyle:
            PRINT_DEBUG("k_EMsgGCSetItemStyle");
            handle_set_item_style(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCAdjustItemEquippedState | protobuf_mask:
            PRINT_DEBUG("k_EMsgGCAdjustItemEquippedState");
            handle_adjust_equip_state(pubData, cubData);
            break;
        case EGCItemMsg::k_EMsgGCSetItemPositions | protobuf_mask:
            PRINT_DEBUG("k_EMsgGCSetItemPositions");
            handle_set_multiple_item_pos(pubData, cubData);
            break;
        default:
            break;
    }

    return k_EGCResultOK;
}

bool Steam_Game_Coordinator::IsMessageAvailable( uint32 *pcubMsgSize )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if (!gc_initialized || incoming_messages.empty()) {
        GcDebugLog(
            "GC_POLL",
            "IsMessageAvailable this=%p gc_initialized=%u queue_size=%zu returning=0",
            static_cast<void *>(this),
            gc_initialized ? 1u : 0u,
            incoming_messages.size()
        );
        *pcubMsgSize = 0;
        return false;
    }

    GC_Message &message = incoming_messages.front();
    *pcubMsgSize = static_cast<uint32>(message.msg_body.size());

    GcDebugLog(
        "GC_CALLBACK",
        "IsMessageAvailable this=%p gc_initialized=%u queue_size=%zu front_emsg=%u size=%u returning=1",
        static_cast<void *>(this),
        gc_initialized ? 1u : 0u,
        incoming_messages.size(),
        gbe::gc::MaskEMsg(message.msg_type),
        *pcubMsgSize
    );

    return true;
}

EGCResults Steam_Game_Coordinator::RetrieveMessage( uint32 *punMsgType, void *pubDest, uint32 cubDest, uint32 *pcubMsgSize )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    const uint32 queued_emsg = incoming_messages.empty() ? 0u : gbe::gc::MaskEMsg(incoming_messages.front().msg_type);
    GcDebugLog(
        incoming_messages.empty() ? "GC_POLL" : "GC_RETRIEVE",
        "queued_emsg=%u this=%p queue_size=%zu pending_size=%zu cubDest=%u",
        queued_emsg,
        static_cast<void *>(this),
        incoming_messages.size(),
        pending_messages.size(),
        cubDest
    );

    if (!gc_initialized || incoming_messages.empty()) {
        *pcubMsgSize = 0;
        return k_EGCResultNoMessage;
    }

    GC_Message &front_message = incoming_messages.front();

    uint32 outsize = static_cast<uint32>(front_message.msg_body.size());
    if (outsize > cubDest) {
        return k_EGCResultBufferTooSmall;
    }

    if (is_welcome_message(front_message)) {
        welcome_received = true;
        welcome_time = std::chrono::high_resolution_clock::now();
    }

    *punMsgType = front_message.msg_type;
    *pcubMsgSize = outsize;
    front_message.msg_body.copy(reinterpret_cast<char *>(pubDest), cubDest);

    if ((front_message.msg_type & protobuf_mask) != 0) {
        LogGcProtoBoundary(
            "GC_RETRIEVE_HEADER",
            "recv",
            static_cast<const void *>(this),
            is_server,
            gbe::gc::MaskEMsg(front_message.msg_type),
            front_message.msg_body.data(),
            outsize
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            std::string inner_frame;
            if (gbe::gc::MaskEMsg(front_message.msg_type) == gbe::gc::kEMsgClientFromGC &&
                gbe::gc::ExtractWrappedClientFromGcPayload(front_message.msg_body, 0u, inner_frame) &&
                inner_frame.size() >= 8u) {
                uint32 inner_raw_emsg = 0;
                std::memcpy(&inner_raw_emsg, inner_frame.data(), sizeof(inner_raw_emsg));
                gbe::gc::GcDecodedPacket tap_pkt{};
                if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, inner_raw_emsg,
                                                  inner_frame.data(), static_cast<uint32>(inner_frame.size()), tap_pkt)) {
                    gbe::diag::RecordGcPacket(
                        gbe::diag::PacketDir::RecvFromGc, is_server, static_cast<const void *>(this),
                        app_id, tap_pkt.inner_emsg, true,
                        tap_pkt.has_target_job, tap_pkt.target_job_id,
                        tap_pkt.body.data(), tap_pkt.body.size());
                }
            } else {
                gbe::gc::GcDecodedPacket tap_pkt{};
                if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, front_message.msg_type,
                                                  front_message.msg_body.data(), outsize, tap_pkt)) {
                    gbe::diag::RecordGcPacket(
                        gbe::diag::PacketDir::RecvFromGc, is_server, static_cast<const void *>(this),
                        app_id, tap_pkt.inner_emsg, false,
                        tap_pkt.has_target_job, tap_pkt.target_job_id,
                        tap_pkt.body.data(), tap_pkt.body.size());
                }
            }
        }
    }

    GC_Message delivered = std::move(incoming_messages.front());
    incoming_messages.pop();

    if (!incoming_messages.empty()) {
        const uint32 next_size = static_cast<uint32>(incoming_messages.front().msg_body.size());
        PostGcMessageAvailableCallback(callbacks, is_server, next_size);
        GcDebugLog(
            "GC_CALLBACK",
            "reposted GCMessageAvailable_t after retrieving msg=%u this=%p next_emsg=%u remaining_queue=%zu pending_size=%zu size=%u",
            gbe::gc::MaskEMsg(*punMsgType),
            static_cast<void *>(this),
            gbe::gc::MaskEMsg(incoming_messages.front().msg_type),
            incoming_messages.size(),
            pending_messages.size(),
            next_size
        );
    }

    if (delivered.on_retrieved)
        delivered.on_retrieved();

    GcDebugLog(
        "GC_RETRIEVE",
        "returned_emsg=%u this=%p size=%u remaining_queue=%zu pending_size=%zu",
        gbe::gc::MaskEMsg(*punMsgType),
        static_cast<void *>(this),
        outsize,
        incoming_messages.size(),
        pending_messages.size()
    );

    return k_EGCResultOK;
}

void Steam_Game_Coordinator::network_callback_inventory_request(Common_Message *msg)
{
    if (is_server)
        return;

    uint64 server_steamid = msg->source_id();

    if (!msg->gameserver_items_messages().has_inventory_request()) {
        PRINT_DEBUG("error empty msg");
        return;
    }

    bool is_gc = msg->gameserver_items_messages().is_gc();
    const auto &request_msg = msg->gameserver_items_messages().inventory_request();
    auto response_msg = new GameServer_Items_Messages::InventoryResponse();
    response_msg->set_steam_api_call(request_msg.steam_api_call());

    size_t sent_count = 0;
    for (const Econ_Item &item : items) {
        if (item.vpk_auto_injected && item.equip_states.empty())
            continue;
        ++sent_count;
        auto new_item = response_msg->add_items();
        new_item->set_id(item.id);
        new_item->set_def(item.def);
        new_item->set_level(item.level);
        new_item->set_quality(static_cast<int32>(item.quality));
        new_item->set_inv_pos(item.inv_pos);
        new_item->set_quantity(item.quantity);
        new_item->set_flags(item.flags);
        new_item->set_origin(item.origin);
        new_item->set_custom_name(item.custom_name);
        new_item->set_custom_desc(item.custom_desc);
        new_item->set_original_id(item.original_id);
        new_item->set_in_use(item.in_use);
        new_item->set_style(item.style);

        for (const auto &[class_id, slot_id] : item.equip_states) {
            auto new_state = new_item->add_equip_states();
            new_state->set_class_id(class_id);
            new_state->set_slot_id(slot_id);
        }

        for (const Econ_Item_Attribute &attr : item.attributes) {
            auto new_attr = new_item->add_attributes();
            new_attr->set_def(attr.def);
            new_attr->set_value(attr.value);
            new_attr->set_value_bytes(attr.value_bytes);
        }
    }

    auto gameserver_items_msg = new GameServer_Items_Messages();
    gameserver_items_msg->set_type(GameServer_Items_Messages::Response_Inventory);
    gameserver_items_msg->set_is_gc(is_gc);
    gameserver_items_msg->set_allocated_inventory_response(response_msg);

    Common_Message new_msg{};
    new_msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
    new_msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    new_msg.set_dest_id(server_steamid);
    network->sendTo(&new_msg, true);

    PRINT_DEBUG("server requested inventory, sent %u / %u items", static_cast<uint32>(sent_count), static_cast<uint32>(items.size()));
}

void Steam_Game_Coordinator::network_callback_inventory_response(Common_Message *msg)
{
    uint64 user_steamid = msg->source_id();

    PRINT_DEBUG("player sent their inventory %llu", user_steamid);
    if (!msg->gameserver_items_messages().has_inventory_response()) {
        PRINT_DEBUG("error empty msg");
        return;
    }

    bool is_gc = msg->gameserver_items_messages().is_gc();
    const auto &response_msg = msg->gameserver_items_messages().inventory_response();
    SteamAPICall_t api_call = response_msg.steam_api_call();

    bool is_unsolicited = (api_call == 0);

    if (!is_unsolicited) {
        auto it = std::find_if(
            pending_items_requests.begin(), pending_items_requests.end(),
            [=](const RequestInventory &item) {
                return item.steam_api_call == response_msg.steam_api_call() &&
                    item.steam_id == user_steamid;
            }
        );
        if (pending_items_requests.end() == it) {
            PRINT_DEBUG("error got player inventory but pending request timedout/removed (doesn't exist)");
            return;
        }
        pending_items_requests.erase(it);
    }

    auto &items = all_user_items[user_steamid];
    items.clear();

    for (const auto &item : response_msg.items()) {
        Econ_Item new_item{};
        new_item.id = item.id();
        new_item.def = item.def();
        new_item.level = item.level();
        new_item.quality = static_cast<EItemQuality>(item.quality());
        new_item.inv_pos = item.inv_pos();
        new_item.quantity = item.quantity();
        new_item.flags = item.flags();
        new_item.origin = item.origin();
        new_item.custom_name = item.custom_name();
        new_item.custom_desc = item.custom_desc();
        new_item.original_id = item.original_id();
        new_item.in_use = item.in_use();
        new_item.style = item.style();
        if (new_item.id == 0)
            continue;

        for (const auto &state : item.equip_states()) {
            new_item.equip_states.insert({ state.class_id(), state.slot_id() });
        }

        for (const auto &attr : item.attributes()) {
            Econ_Item_Attribute new_attr{};
            new_attr.def = attr.def();
            new_attr.value = attr.value();
            new_attr.value_bytes = attr.value_bytes();
            if (new_attr.def == 0)
                continue;

            new_item.attributes.push_back(new_attr);
        }

        if (!check_econ_item_name(new_item.custom_name)) {
            new_item.custom_name.clear();
        }

        if (!check_econ_item_desc(new_item.custom_desc)) {
            new_item.custom_desc.clear();
        }

        items.push_back(new_item);
    }

    if (is_gc) {
        callback_items_received(user_steamid, items);
    } else {
        server_items()->callback_items_received(user_steamid, items.size(), api_call, true);
    }

    PRINT_DEBUG("got player inventory: %u items", response_msg.items_size());

    if (dota_gc_) {
        dota_gc_->OnInventoryResponseReceived(user_steamid, items, is_gc && is_unsolicited);
    }
}

void Steam_Game_Coordinator::network_callback_item_update(Common_Message *msg)
{
    uint64 user_steamid = msg->source_id();

    PRINT_DEBUG("player updated an item %llu", user_steamid);
    if (!msg->gameserver_items_messages().has_item_update()) {
        PRINT_DEBUG("error empty msg");
        return;
    }

    if (!all_user_items.count(user_steamid)) {
        PRINT_DEBUG("error no inventory for player", user_steamid);
        return;
    }

    bool is_gc = msg->gameserver_items_messages().is_gc();
    const auto &inventory_msg = msg->gameserver_items_messages().item_update();
    uint64 item_id = inventory_msg.id();

    auto &items = all_user_items.at(user_steamid);

    for (Econ_Item &item : items) {
        if (item.id != item_id)
            continue;

        if (inventory_msg.has_inv_pos()) {
            item.inv_pos = inventory_msg.inv_pos();
            PRINT_DEBUG("got updated item inventory pos: %llu 0x%08X", item_id, inventory_msg.inv_pos());
        }

        if (inventory_msg.has_style()) {
            item.style = inventory_msg.style();
            PRINT_DEBUG("got updated item style: %llu %u", item_id, inventory_msg.style());
        }

        if (inventory_msg.has_equip_states()) {
            item.equip_states.clear();
            for (const auto &state : inventory_msg.equip_states()) {
                item.equip_states.insert({ state.class_id(), state.slot_id() });
            }
            PRINT_DEBUG("got updated item equip states: %llu", item_id);
        }

        if (is_gc) {
            callback_item_updated(user_steamid, item);
        } else if (inventory_msg.has_inv_pos()) {
            server_items()->callback_item_pos_updated(user_steamid, item_id, inventory_msg.inv_pos());
        }

        return;
    }

    PRINT_DEBUG("error item %llu not found", item_id);
}

void Steam_Game_Coordinator::network_callback_item_deletion(Common_Message *msg)
{
    uint64 user_steamid = msg->source_id();

    PRINT_DEBUG("player deleted inventory item %llu", user_steamid);
    if (!msg->gameserver_items_messages().has_item_deletion()) {
        PRINT_DEBUG("error empty msg");
        return;
    }

    if (!all_user_items.count(user_steamid)) {
        PRINT_DEBUG("error no inventory for player", user_steamid);
        return;
    }

    bool is_gc = msg->gameserver_items_messages().is_gc();
    const auto &delete_msg = msg->gameserver_items_messages().item_deletion();
    uint64 item_id = delete_msg.item_id();

    auto &items = all_user_items.at(user_steamid);

    for (auto it = items.begin(); it != items.end(); it++) {
        if (it->id != item_id)
            continue;

        items.erase(it);

        if (is_gc) {
            callback_item_deleted(user_steamid, item_id);
        } else {
            server_items()->callback_item_deleted(user_steamid, item_id);
        }

        PRINT_DEBUG("deleted player's inventory item: %llu", item_id);
        return;
    }

    PRINT_DEBUG("error item %llu not found", item_id);
}

void Steam_Game_Coordinator::network_callback_respawn_request(Common_Message *msg)
{
    if (!is_server)
        return;

    uint64 user_steamid = msg->source_id();
    if (!all_user_items.count(user_steamid))
        return;

    callback_respawn_request(user_steamid);
}

void Steam_Game_Coordinator::network_callback(Common_Message *msg)
{
    if (msg->source_id() == settings->get_local_steam_id().ConvertToUint64())
        return;

    if (msg->has_gameserver_items_messages()) {
        switch (msg->gameserver_items_messages().type()) {
            case GameServer_Items_Messages::Request_Inventory:
                network_callback_inventory_request(msg);
                break;
            case GameServer_Items_Messages::Response_Inventory:
                network_callback_inventory_response(msg);
                break;
            case GameServer_Items_Messages::Request_UpdateItem:
                network_callback_item_update(msg);
                break;
            case GameServer_Items_Messages::Request_DeleteItem:
                network_callback_item_deletion(msg);
                break;
            case GameServer_Items_Messages::Request_Respawn:
                network_callback_respawn_request(msg);
                break;
            default:
                PRINT_DEBUG("unhandled type %i", (int)msg->gameserver_items_messages().type());
                break;
        }
    } else if (msg->has_friend_messages()) {
        if (dota_gc_ && gc_initialized && dota_gc_->HandleFriendMessage(msg))
            return;
    } else if (msg->has_steam_messages()) {
        if (dota_gc_ && gc_initialized && dota_gc_->HandleSteamMessage(msg))
            return;
    } else if (msg->has_low_level()) {
        if (!is_server && gc_initialized) {
            CSteamID user_steamid;
            user_steamid.SetFromUint64(msg->source_id());

            if (user_steamid.BIndividualAccount()) {
                switch (msg->low_level().type()) {
                    case Low_Level::CONNECT:
                        request_user_items(user_steamid, generate_steam_api_call_id(), true);
                        break;
                    case Low_Level::DISCONNECT:
                        remove_user_items(user_steamid);
                        if (dota_gc_) {
                            dota_gc_->OnPeerLowLevelDisconnect();
                        }
                        break;
                }
            }
        }
    }
}

void Steam_Game_Coordinator::RunCallbacks()
{
    if (!gc_initialized)
        return;

    if (delay_init && welcome_received && check_timedout(welcome_time, 0.2)) {
        delay_init = false;
    }

    if (dota_gc_) {
        dota_gc_->OnRunCallbacks();
    }

    auto due_time = [](const GC_Message &message) {
        return message.created + std::chrono::duration_cast<std::chrono::high_resolution_clock::duration>(std::chrono::duration<double>(message.post_in));
    };

    std::stable_sort(
        pending_messages.begin(),
        pending_messages.end(),
        [&due_time](const GC_Message &lhs, const GC_Message &rhs) {
            const auto lhs_due = due_time(lhs);
            const auto rhs_due = due_time(rhs);
            if (lhs_due != rhs_due)
                return lhs_due < rhs_due;
            return lhs.sequence < rhs.sequence;
        }
    );

    for (auto it = pending_messages.begin(); it != pending_messages.end();) {
        if (delay_init && !is_welcome_message(*it)) {
            it++;
            continue;
        }

        if (check_timedout(it->created, it->post_in)) {
            apply_ready_hook(*it);
            const uint32 ready_size = static_cast<uint32>(it->msg_body.size());
            const uint32 ready_emsg = gbe::gc::MaskEMsg(it->msg_type);
            incoming_messages.push(std::move(*it));

            PostGcMessageAvailableCallback(callbacks, is_server, ready_size);

            GcDebugLog(
                "GC_CALLBACK",
                "moved pending msg=%u this=%p to incoming queue_size=%zu pending_size_before_erase=%zu size=%u and posted GCMessageAvailable_t",
                ready_emsg,
                static_cast<void *>(this),
                incoming_messages.size(),
                pending_messages.size(),
                ready_size
            );

            it = pending_messages.erase(it);
        } else {
            it++;
        }
    }

    for (auto it = pending_items_requests.begin(); it != pending_items_requests.end();) {
        if (check_timedout(it->created, 7.0)) {
            if (!it->is_gc) {
                server_items()->callback_items_received(it->steam_id, items.size(), it->steam_api_call, false);
            }

            PRINT_DEBUG("player inventory request timeout %llu", it->steam_id);
            it = pending_items_requests.erase(it);
        } else {
            it++;
        }
    }
}
