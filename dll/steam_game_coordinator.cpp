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
#include "dll/gbe_dota_reconnect_shared.h"
#include "dota2/econ_unlock_items.h"
#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_message_router.h"
#include <atomic>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <sstream>
#include <iomanip>
#include <random>
#include <string>
#include <vector>
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <tf2/tf_gcmessages.pb.h>
#include <dota/dota_gcmessages.pb.h>
#include <csgo/csgo_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"

static GBE_SharedDotaLobbyState GBE_shared_dota_lobby_state;
static bool GBE_pending_dota_normal_signout_finalize_after_25 = false;
static uint64 GBE_pending_dota_normal_signout_finalize_lobby_id = 0;
static GBE_DotaLootListData GBE_vpk_loot_data;

// --- Dota reconnect shared state ---
std::atomic<bool> GBE_dota_reconnect_eligible{true};

bool GBE_GetDotaReconnectContext(GBE_DotaReconnectContext *out)
{
    if (!out)
        return false;
    if (!GBE_shared_dota_lobby_state.valid || !GBE_shared_dota_lobby_state.active)
        return false;
    if (GBE_shared_dota_lobby_state.game_state < 2u)
        return false;
    if (GBE_shared_dota_lobby_state.connect.empty())
        return false;
    if (GBE_shared_dota_lobby_state.server_id == 0)
        return false;

    out->server_id = GBE_shared_dota_lobby_state.server_id;
    out->game_state = GBE_shared_dota_lobby_state.game_state;
    std::strncpy(out->connect, GBE_shared_dota_lobby_state.connect.c_str(), sizeof(out->connect) - 1);
    out->connect[sizeof(out->connect) - 1] = '\0';
    out->owner_steam_id = GBE_shared_dota_lobby_state.owner_steam_id;
    return true;
}
// --- End Dota reconnect shared state ---


static GBE_DotaServerHelloContext GBE_last_dota_server_hello_context;

bool Steam_Game_Coordinator::gc_enabled()
{
    if (gc_profile == GC_PROFILE_DOTA2)
        return settings && settings->get_local_game_id().AppID() == GBE_kDotaAppId;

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
        if (app_id == GBE_kDotaAppId) {
            gc_profile = GC_PROFILE_DOTA2;
            GBE_GC_DebugLog("GC_CONFIG", "auto-enabled Dota2 GC profile for app %u", app_id);
        } else if (app_id == GBE_kCsgoAppId) {
            gc_profile = GC_PROFILE_CSGO;
            GBE_GC_DebugLog("GC_CONFIG", "auto-enabled CSGO GC profile for app %u", app_id);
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
            // Portal 2 is pretty much entirely compatible with TF2 protobuf structs so we can just
            // make it an alias for TF2 profile.
            //gc_profile = GC_PROFILE_PORTAL2;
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
        if (app_id == GBE_kDotaAppId) {
            gc_profile = GC_PROFILE_DOTA2;
            GBE_GC_DebugLog("GC_CONFIG", "fell back to Dota2 GC profile for app %u", app_id);
        } else if (app_id == GBE_kCsgoAppId) {
            gc_profile = GC_PROFILE_CSGO;
            GBE_GC_DebugLog("GC_CONFIG", "fell back to CSGO GC profile for app %u", app_id);
        }
    }
}

bool Steam_Game_Coordinator::is_welcome_message(const GC_Message &message)
{
    uint32 msg_type = message.msg_type & (~protobuf_mask);
    return (msg_type == 4004 ||
        msg_type == 4005);
}

void Steam_Game_Coordinator::GBE_ApplyQueuedLobbyState(const GC_Message &message)
{
    if (!message.apply_lobby_state)
        return;

    if (gc_profile == GC_PROFILE_DOTA2 && (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)) {
        if (GBE_shared_dota_lobby_state.valid && GBE_shared_dota_lobby_state.active && GBE_shared_dota_lobby_state.lobby_id != 0) {
            GBE_RestoreSharedDotaLobbyState("queued_state_preapply");
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "queued lobby state has no full local/shared lobby context this=%p shared_valid=%u shared_active=%u shared_lobby_id=%llu msg=%u state=%u game_state=%u",
                static_cast<void *>(this),
                GBE_shared_dota_lobby_state.valid ? 1u : 0u,
                GBE_shared_dota_lobby_state.active ? 1u : 0u,
                static_cast<unsigned long long>(GBE_shared_dota_lobby_state.lobby_id),
                GBE_GC_MaskedEMsg(message.msg_type),
                message.lobby_state,
                message.lobby_game_state
            );
        }
    }

    GBE_local_lobby.state = message.lobby_state;
    GBE_local_lobby.game_state = message.lobby_game_state;

    if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
        if (GBE_local_lobby.launch_phase < GBE_kDotaLaunchPhaseSetupSynced)
            GBE_local_lobby.launch_phase = GBE_kDotaLaunchPhaseSetupSynced;
    } else if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 0u) {
        if (GBE_local_lobby.launch_phase < GBE_kDotaLaunchPhaseRunQueued)
            GBE_local_lobby.launch_phase = GBE_kDotaLaunchPhaseRunQueued;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Applied queued state=%u game_state=%u launch_phase=%s msg=%u active=%u lobby_id=%llu server_id=%llu",
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
        GBE_GC_MaskedEMsg(message.msg_type),
        GBE_local_lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id)
    );

    GBE_ReapplyDotaPracticeLobbyLaunchRichPresence("queued_state");

    if (gc_profile == GC_PROFILE_DOTA2 &&
        is_server &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.game_state >= 1u) {
        GBE_PushDotaLaunchStateToClientPeer("queued_state");
    }

    GBE_PublishSharedDotaLobbyState("queued_state");
}

void Steam_Game_Coordinator::push_incoming(uint32 msg_type, const std::string &message, double delay, bool apply_lobby_state, uint32 lobby_state, uint32 lobby_game_state)
{
    PRINT_DEBUG("%u %.2f", msg_type, delay);

    GC_Message new_item;
    new_item.msg_type = msg_type;
    new_item.msg_body = message;
    new_item.created = std::chrono::high_resolution_clock::now();
    new_item.post_in = delay;
    new_item.sequence = ++pending_message_sequence;
    new_item.apply_lobby_state = apply_lobby_state;
    new_item.lobby_state = lobby_state;
    new_item.lobby_game_state = lobby_game_state;
    pending_messages.push_back(new_item);

    GBE_GC_DebugLog(
        "GC_CALLBACK",
        "queued delayed msg=%u this=%p delay=%.3f pending_size=%zu incoming_size=%zu apply_state=%u lobby_state=%u game_state=%u",
        GBE_GC_MaskedEMsg(msg_type),
        static_cast<void *>(this),
        delay,
        pending_messages.size(),
        incoming_messages.size(),
        apply_lobby_state ? 1u : 0u,
        lobby_state,
        lobby_game_state
    );
}

bool Steam_Game_Coordinator::GBE_ShouldDiscardQueuedDotaLaunchMessageForAbandon(uint32 masked_emsg) const
{
    switch (masked_emsg) {
        case GBE_kDotaCacheSubscribed:
        case GBE_kDotaPracticeLobbyDetailsUpdate:
        case 7034u:
        case 5501u:
        case 5575u:
        case 779u:
        case 766u:
            return true;
        default:
            return false;
    }
}

void Steam_Game_Coordinator::GBE_DiscardQueuedDotaLaunchMessagesForAbandon(const char *reason)
{
    auto discard_for_instance = [reason](Steam_Game_Coordinator *coordinator) {
        if (!coordinator)
            return;

        size_t removed_pending = 0;
        for (auto it = coordinator->pending_messages.begin(); it != coordinator->pending_messages.end();) {
            if (coordinator->GBE_ShouldDiscardQueuedDotaLaunchMessageForAbandon(GBE_GC_MaskedEMsg(it->msg_type))) {
                it = coordinator->pending_messages.erase(it);
                ++removed_pending;
            } else {
                ++it;
            }
        }

        size_t removed_incoming = 0;
        std::queue<GC_Message> filtered_incoming;
        while (!coordinator->incoming_messages.empty()) {
            GC_Message queued = coordinator->incoming_messages.front();
            coordinator->incoming_messages.pop();
            if (coordinator->GBE_ShouldDiscardQueuedDotaLaunchMessageForAbandon(GBE_GC_MaskedEMsg(queued.msg_type))) {
                ++removed_incoming;
                continue;
            }
            filtered_incoming.push(std::move(queued));
        }
        coordinator->incoming_messages.swap(filtered_incoming);

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Discarded queued launch messages for abandon reason=%s this=%p is_server=%u removed_pending=%zu removed_incoming=%zu remaining_pending=%zu remaining_incoming=%zu",
            reason ? reason : "unknown",
            static_cast<void *>(coordinator),
            coordinator->is_server ? 1u : 0u,
            removed_pending,
            removed_incoming,
            coordinator->pending_messages.size(),
            coordinator->incoming_messages.size()
        );
    };

    discard_for_instance(this);

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client)
        return;

    Steam_Game_Coordinator *peer = is_server ? steam_client->steam_game_coordinator : steam_client->steam_gameserver_game_coordinator;
    if (peer && peer != this)
        discard_for_instance(peer);
}

bool Steam_Game_Coordinator::GBE_ShouldSuppressDotaAbandonedLobby(uint64 lobby_id) const
{
    return gc_profile == GC_PROFILE_DOTA2 && lobby_id != 0 && GBE_suppressed_dota_abandon_lobby_id == lobby_id;
}

void Steam_Game_Coordinator::GBE_MarkDotaAbandonedLobbySuppressed(uint64 lobby_id, const char *reason)
{
    if (gc_profile != GC_PROFILE_DOTA2 || lobby_id == 0)
        return;

    auto mark_for_instance = [lobby_id, reason](Steam_Game_Coordinator *coordinator) {
        if (!coordinator || coordinator->gc_profile != GC_PROFILE_DOTA2)
            return;

        coordinator->GBE_suppressed_dota_abandon_lobby_id = lobby_id;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Suppressing stale abandoned lobby updates reason=%s this=%p is_server=%u lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(coordinator),
            coordinator->is_server ? 1u : 0u,
            static_cast<unsigned long long>(lobby_id)
        );
    };

    mark_for_instance(this);

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client)
        return;

    Steam_Game_Coordinator *peer = is_server ? steam_client->steam_game_coordinator : steam_client->steam_gameserver_game_coordinator;
    if (peer && peer != this)
        mark_for_instance(peer);
}

void Steam_Game_Coordinator::GBE_ClearDotaAbandonedLobbySuppression(uint64 lobby_id, const char *reason)
{
    if (gc_profile != GC_PROFILE_DOTA2 || lobby_id == 0 || GBE_suppressed_dota_abandon_lobby_id != lobby_id)
        return;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Clearing abandoned lobby suppression reason=%s this=%p is_server=%u lobby_id=%llu",
        reason ? reason : "unknown",
        static_cast<void *>(this),
        is_server ? 1u : 0u,
        static_cast<unsigned long long>(lobby_id)
    );
    GBE_suppressed_dota_abandon_lobby_id = 0;
}

void Steam_Game_Coordinator::push_incoming_now(uint32 msg_type, const std::string &message, bool apply_lobby_state, uint32 lobby_state, uint32 lobby_game_state)
{
    GC_Message new_item;
    new_item.msg_type = msg_type;
    new_item.msg_body = message;
    new_item.created = std::chrono::high_resolution_clock::now();
    new_item.post_in = 0.0;
    new_item.sequence = ++pending_message_sequence;
    new_item.apply_lobby_state = apply_lobby_state;
    new_item.lobby_state = lobby_state;
    new_item.lobby_game_state = lobby_game_state;
    GBE_ApplyQueuedLobbyState(new_item);
    incoming_messages.push(new_item);

    GCMessageAvailable_t data{};
    data.m_nMessageSize = static_cast<uint32>(message.size());
    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);

    GBE_GC_DebugLog(
        "GC_CALLBACK",
        "queued msg=%u this=%p size=%u queue_size=%zu pending_size=%zu apply_state=%u lobby_state=%u game_state=%u and posted GCMessageAvailable_t",
        GBE_GC_MaskedEMsg(msg_type),
        static_cast<void *>(this),
        static_cast<uint32>(message.size()),
        incoming_messages.size(),
        pending_messages.size(),
        apply_lobby_state ? 1u : 0u,
        lobby_state,
        lobby_game_state
    );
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

    if (!protohdr.ParseFromArray(p, hdr.m_cubProtoBufExtHdr))
        return { hdr, protohdr, protomsg, false };

    p += hdr.m_cubProtoBufExtHdr;

    int protomsg_size = static_cast<int>(end - p);
    if (!protomsg.ParseFromArray(p, protomsg_size))
        return { hdr, protohdr, protomsg, false };

    return { hdr, protohdr, protomsg, true };
}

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
        static bool vpk_items_loaded = false;
        static std::vector<GBE_DotaItemDef> vpk_item_defs;
        static GBE_DotaStyleUnlockInfo vpk_style_unlock{};
        static bool vpk_items_disabled = false;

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
                GBE_vpk_loot_data = std::move(vpk_data.loot_data);
                GBE_GC_DebugLog("GC_DOTA_ITEMS", "loaded %zu cosmetic item defs from VPK items_game.txt (style_unlock_attrs=%s loot_lists=%zu treasures=%zu tools=%zu bundles=%zu)",
                    vpk_item_defs.size(), vpk_style_unlock.found ? "found" : "not_found",
                    GBE_vpk_loot_data.loot_lists.size(), GBE_vpk_loot_data.treasure_to_loot_list.size(),
                    GBE_vpk_loot_data.tool_to_loot_list.size(), GBE_vpk_loot_data.bundle_contents.size());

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

            // Collect existing def_indices from user items to avoid duplicates
            std::unordered_set<uint32_t> existing_defs;
            for (const Econ_Item &item : local_items) {
                existing_defs.insert(item.def);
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

            // Item ID: use a simple sequential scheme.
            // Start from a base that won't collide with user items.json
            // (which go through item_id_local_to_network and use high bits for account_id).
            // We use IDs in [0x40000001 .. 0x40000001+N] with account_id in high 32 bits.
            const uint32_t account_id = steam_id.GetAccountID();
            uint32_t item_seq = 1; // sequential counter within our block
            size_t injected_count = 0;

            for (const auto &def : vpk_item_defs) {
                if (existing_defs.count(def.def_index)) continue;
                if (injected_count >= max_items) break;

                CSOEconItem proto_item;
                // ID format: high 32 bits = base marker (0x40), low 32 bits = account_id XOR seq
                // This avoids collision with item_id_local_to_network which puts seq in high bits
                uint64_t item_id = (static_cast<uint64_t>(0x40000000u + item_seq) << 32ull) | static_cast<uint64_t>(account_id);
                proto_item.set_id(item_id);
                proto_item.set_account_id(account_id);
                proto_item.set_def_index(def.def_index);
                // Inventory position: use backpack region.
                // Dota uses bit 31 clear, bits 0-15 for position.
                // Position 0 means "not in backpack", valid positions start at 1.
                proto_item.set_inventory(item_seq); // simple 1-based position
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

                // Add attr=400 (unlocked styles bitmask) to ALL items unconditionally.
                // Setting 0xFFFFFFFF ensures all styles are unlocked from the start,
                // so the client never shows "locked" UI for any style variant.
                // For single-style items this is harmless (style 0 is always available).
                {
                    auto *attr = proto_item.add_attribute();
                    attr->set_def_index(400u);
                    uint32_t all_unlocked = 0xFFFFFFFFu;
                    std::string val_bytes(reinterpret_cast<const char *>(&all_unlocked), 4);
                    attr->set_value_bytes(val_bytes);
                }

                item_object->add_object_data(proto_item.SerializeAsString());

                // Also add to in-memory items vector so equip handler (2569) can find them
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

                // Add style unlock attr to in-memory item (all items get attr 400)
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

                // Inject sticker quality variants (quality field = 22, 23, 24)
                // Each sticker has Glitter/Holo/Gold variants that the client
                // treats as separate collectible items. The variant is determined
                // by CSOEconItem.quality field, not by attributes.
                // These do NOT count against max_items to avoid displacing other base items.
                if (def.is_sticker) {
                    static const uint32_t sticker_variant_qualities[] = { 22, 23, 24 };
                    for (uint32_t sq : sticker_variant_qualities) {
                        CSOEconItem variant_item;
                        uint64_t var_id = (static_cast<uint64_t>(0x40000000u + item_seq) << 32ull) | static_cast<uint64_t>(account_id);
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

                        // In-memory copy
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

                        items.push_back(var_mem);
                        item_seq++;
                    }
                }
            }

            GBE_GC_DebugLog("GC_DOTA_ITEMS", "injected %zu CSOEconItem entries from %zu unique defs (skipped %zu existing)",
                injected_count, vpk_item_defs.size(), existing_defs.size());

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

uint64 Steam_Game_Coordinator::item_id_local_to_network(uint64 item_id)
{
    if (item_id == 0)
        return 0;

    // Add SteamID to item ID to avoid ID collisions in multiplayer games.
    uint32 account_id = settings->get_local_steam_id().GetAccountID();

    if (settings->use_32bit_inventory_item_ids) {
        // 32-bit mode
        item_id <<= 20ull;
        item_id |= static_cast<uint64>(account_id) & 0x000FFFFFull;
    } else {
        // 64-bit mode
        item_id <<= 32ull;
        item_id |= static_cast<uint64>(account_id);
    }

    return item_id;
}

uint64 Steam_Game_Coordinator::item_id_network_to_local(uint64 item_id)
{
    if (settings->use_32bit_inventory_item_ids) {
        // 32-bit mode
        item_id >>= 20ull;
    } else {
        // 64-bit mode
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
        // Strings are passed as UTF-8 which is good for us since we can just copy std::string as is.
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

    // Only declare equipped_state presence when the item actually has equip
    // data.  Setting contains_equipped_state=true on items with an empty
    // equipped_state list causes the engine to "lock in" the item as
    // unequipped in the SO cache established by the login CacheSubscribed.
    // Subsequent emsg=26 (UpdateMultiple) cannot override this because the
    // shared SO cache is already marked [in cache].  By omitting the flag
    // for items without equip_states, the engine treats their equip status
    // as unknown, allowing later updates to take effect.
    if (!item.equip_states.empty()) {
        proto_item.set_contains_equipped_state(true);
        proto_item.set_contains_equipped_state_v2(true);
    }

    for (const auto &[class_id, slot_id] : item.equip_states) {
        auto proto_equip = proto_item.add_equipped_state();
        proto_equip->set_new_class(class_id);
        proto_equip->set_new_slot(slot_id);
    }

    // Serialize all item attributes (including attr=400 for style unlock)
    for (const Econ_Item_Attribute &attr : item.attributes) {
        auto proto_attr = proto_item.add_attribute();
        proto_attr->set_def_index(attr.def);
        if (gc_version < 20130319 || is_portal2) {
            // Derp.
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

        // Let the others know, too.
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
            // Equip the item into this slot.
            item.equip_states.insert_or_assign(new_class_id, new_slot_id);
        } else {
            // Unequip whatever else we had in this slot.
            auto it = item.equip_states.find(new_class_id);
            if (it == item.equip_states.end() || it->second != new_slot_id)
                continue;

            item.equip_states.erase(it);
        }

        // Let the others know, too.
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

void Steam_Game_Coordinator::GBE_MaybePrimeDotaServerWelcomeFromCache(const char *reason)
{
    if (!is_server || gc_profile != GC_PROFILE_DOTA2 || !GBE_last_dota_server_hello_context.valid)
        return;

    if (!gc_initialized)
        initialize_gc();

    GBE_RestoreSharedDotaLobbyState("prime_server_welcome");

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || welcome_received)
        return;

    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "skipping cached ServerWelcome for suppressed abandoned lobby reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        return;
    }

    std::queue<GC_Message> queued_messages = incoming_messages;
    while (!queued_messages.empty()) {
        if (GBE_GC_MaskedEMsg(queued_messages.front().msg_type) == EGCBaseClientMsg::k_EMsgGCServerWelcome)
            return;
        queued_messages.pop();
    }

    std::string welcome_message;
    if (!GBE_BuildDirectDotaServerWelcome(
            settings->get_local_steam_id().ConvertToUint64(),
            settings->get_local_game_id().AppID(),
            GBE_last_dota_server_hello_context,
            welcome_message)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "failed priming cached ServerWelcome reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        return;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "priming cached ServerWelcome reason=%s lobby_id=%llu size=%zu active_version=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        welcome_message.size(),
        GBE_last_dota_server_hello_context.active_version
    );
    push_incoming_now(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);

    std::string runtime_cache_message;
    const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = GBE_GetDotaLobbyOwnerAccountId();
    const bool launch_started = GBE_local_lobby.match_id != 0;
    const bool built_runtime_cache = GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(
        GBE_local_lobby,
        GBE_local_lobby.owner_name,
        runtime_cache_message,
        true);

    if (built_runtime_cache && !GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_RecordDotaLobbyCacheSubscriptionState(runtime_cache_message, "prime_server_welcome_current_cache_subscribed");
        push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "queued synthetic CacheSubscribed after cached ServerWelcome reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_started=%u owner_steam_id=%llu owner_account_id=%u size=%zu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id),
            launch_started ? 1u : 0u,
            static_cast<unsigned long long>(owner_steam_id),
            owner_account_id,
            runtime_cache_message.size()
        );
    } else if (!built_runtime_cache) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "failed building synthetic CacheSubscribed after cached ServerWelcome reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    } else {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "skipped synthetic CacheSubscribed after cached ServerWelcome for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    }
}

void Steam_Game_Coordinator::callback_items_received(CSteamID steam_id, const std::vector<Econ_Item> &items)
{
    if (!gc_initialized)
        return;

    if (is_server && gc_profile == GC_PROFILE_DOTA2) {
        GBE_RestoreSharedDotaLobbyState("callback_items_received");

        if (GBE_local_lobby.active &&
            GBE_local_lobby.lobby_id != 0 &&
            steam_id.BIndividualAccount() &&
            steam_id.ConvertToUint64() == GBE_GetDotaLobbyOwnerSteamId()) {
            // Skip the full generic CacheSubscribed (too large, e.g. 27k items / 706KB)
            // but still push equipped-only items so the server engine creates wearables.
            // Push to server GC for remote players
            if (GBE_PushDotaPlayerEquippedItemsCacheToGC(this, steam_id, items, false, "callback_items_received_owner_skip_server")) {
                size_t equipped_count = 0;
                for (const Econ_Item &item : items) {
                    if (!item.equip_states.empty())
                        ++equipped_count;
                }
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "pushed owner equipped-only CacheSubscribed for server (skipped full generic): steam_id=%llu lobby_id=%llu state=%u game_state=%u equipped=%zu total=%zu",
                    static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    equipped_count,
                    items.size()
                );
            } else {
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "skipping generic CacheSubscribed for active dota owner (no equipped items): steam_id=%llu lobby_id=%llu state=%u game_state=%u items=%zu",
                    static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    items.size()
                );
            }
            return;
        }

        // [FIX] In a listen server, never push the host's full generic
        // CacheSubscribed (706KB / 27k items) to the server engine.  The
        // shared SO cache already has these items from the login
        // CacheSubscribed.  Pushing them again with no equipped_state
        // pollutes the server engine's item cache and prevents the later
        // equip-forward CacheSubscribed (with equipped items) from creating
        // wearable entities.  Just skip entirely -- the equip-forward path
        // will push the correct equipped-only CacheSubscribed when needed.
        //
        // Detection: check if steam_id matches client GC's local ID, OR if
        // the item count matches the client GC's full inventory (covers the
        // case where source_id is the game-server steam ID instead of the
        // player's personal ID).
        Steam_Client *steam_client = get_steam_client();
        Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;
        if (client_gc) {
            const bool is_host_by_id = (steam_id.ConvertToUint64() == client_gc->settings->get_local_steam_id().ConvertToUint64());
            const bool is_host_by_inventory = (!items.empty() && items.size() == client_gc->get_items().size());
            if (is_host_by_id || is_host_by_inventory) {
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "skipping generic CacheSubscribed for host (fallback): steam_id=%llu lobby_active=%d lobby_id=%llu items=%zu match_by_id=%d match_by_inv=%d",
                    static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                    GBE_local_lobby.active ? 1 : 0,
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    items.size(),
                    is_host_by_id ? 1 : 0,
                    is_host_by_inventory ? 1 : 0
                );
                return;
            }
        }
    }

    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheSubscribed;
        std::string message = build_msg_header();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint16 num_types = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint16>(message, num_types);

        // econ items (1)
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

    if (gc_profile == GC_PROFILE_DOTA2 &&
        GBE_local_lobby.active &&
        GBE_local_lobby.lobby_id != 0 &&
        GBE_local_lobby.state < 3u &&
        steam_id.BIndividualAccount() &&
        steam_id.ConvertToUint64() == GBE_GetDotaLobbyOwnerSteamId()) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping generic CacheUnsubscribed for active dota owner steam_id=%llu lobby_id=%llu state=%u game_state=%u launch_phase=%s is_server=%u",
            static_cast<unsigned long long>(steam_id.ConvertToUint64()),
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
            is_server ? 1u : 0u
        );
        return;
    }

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

void Steam_Game_Coordinator::callback_respawn_request(CSteamID steam_id)
{
    if (!gc_initialized)
        return;

    uint32 msg_type = EGCItemMsg::k_EMsgGCRespawnPostLoadoutChange;
    std::string message = build_msg_header();
    ser_var<uint64>(message, steam_id.ConvertToUint64());

    push_incoming(msg_type, message);
}

void Steam_Game_Coordinator::steam_network_callback(void *object, Common_Message *msg)
{
    //PRINT_DEBUG_ENTRY();

    auto inst = (Steam_Game_Coordinator *)object;
    inst->network_callback(msg);
}

void Steam_Game_Coordinator::steam_run_every_runcb(void *object)
{
    // PRINT_DEBUG_ENTRY();

    Steam_Game_Coordinator *steam_gamecoordinator = (Steam_Game_Coordinator *)object;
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
        GBE_GC_DebugLog(
            "GC_INIT",
            "eagerly initializing Dota2 GC from constructor this=%p is_server=%u",
            static_cast<void *>(this),
            this->is_server ? 1u : 0u
        );
        initialize_gc();
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "coordinator init this=%p is_server=%u shared_lobby=%p shared_valid=%u active=%u lobby_id=%llu match_id=%llu state=%u game_state=%u",
        static_cast<void *>(this),
        this->is_server ? 1u : 0u,
        static_cast<void *>(&GBE_shared_dota_lobby_state),
        GBE_shared_dota_lobby_state.valid ? 1u : 0u,
        GBE_shared_dota_lobby_state.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_shared_dota_lobby_state.lobby_id),
        static_cast<unsigned long long>(GBE_shared_dota_lobby_state.match_id),
        GBE_shared_dota_lobby_state.state,
        GBE_shared_dota_lobby_state.game_state
    );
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
        GBE_RestoreSharedDotaLobbyState("initialize_gc");
        GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot("initialize_gc");
        GBE_GC_DebugLog("GC_INIT", "initialized Dota2 GC profile for app %u", settings->get_local_game_id().AppID());
        return;
    }

    if (is_server) {
        callback_server_welcome();
    } else {
        callback_client_welcome();

        // Load user's items.
        const auto &items = load_items_from_file();
        callback_items_received(settings->get_local_steam_id(), items);
    }

    // Wait a bit until after the game has received welcome message from us before posting anything else.
    // This avoids a race condition that can cause the game to receive inventory before parsing item schema.
    // For old versions of TF2, we can't do that because they instead have a different bug where receiving
    // the inventory late causes erroneous "new items" notifications.
    if (gc_version >= 20110414) {
        delay_init = true;
    }
}

void Steam_Game_Coordinator::shutdown_gc()
{
    if (!gc_initialized)
        return;

    GBE_GC_DebugLog(
        "GC_INIT",
        "shutdown GC this=%p is_server=%u profile=%u pending_size=%zu incoming_size=%zu active=%u lobby_id=%llu state=%u game_state=%u",
        static_cast<void *>(this),
        is_server ? 1u : 0u,
        static_cast<uint32>(gc_profile),
        pending_messages.size(),
        incoming_messages.size(),
        GBE_local_lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        GBE_local_lobby.state,
        GBE_local_lobby.game_state
    );

    items_loaded = false;
    items.clear();
    all_user_items.clear();
    pending_items_requests.clear();
    pending_messages.clear();
    while (incoming_messages.size())
        incoming_messages.pop();

    welcome_received = false;
    delay_init = false;
    GBE_dota_login_sync_sent = false;
    GBE_dota_host_showcase_equip_pushed = false;
    GBE_dota_private_lobby_snapshot_replayed = false;
    GBE_last_dota_launch_state_pushed_game_state = 0;
    GBE_last_lobby_poll_time = {};
    gc_initialized = false;
}

const std::vector<Econ_Item> &Steam_Game_Coordinator::load_items_from_file()
{
    if (items_loaded)
        return items;

    items_loaded = true;

    nlohmann::json items_json;
    if (!local_storage->load_json_file("", items_user_file, items_json))
        return items;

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
            new_item.def = it->value("definition", 0u); // 0 is a valid item definition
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
                    if (new_attr.def == 0) // 0 is not a valid attribute definition, however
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
                        if (!GBE_DecodeHexString(hex.c_str(), new_attr.value_bytes))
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

        new_item.id = item_id_local_to_network(new_item.id);
        new_item.original_id = item_id_local_to_network(new_item.original_id);

        // Check custom name and custom description limits.
        if (!check_econ_item_name(new_item.custom_name)) {
            new_item.custom_name.clear();
        }

        if (!check_econ_item_desc(new_item.custom_desc)) {
            new_item.custom_desc.clear();
        }

        items.push_back(new_item);
    }

    return items;
}

void Steam_Game_Coordinator::save_items_to_file()
{
    nlohmann::json items_json;

    for (const Econ_Item &item : items) {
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
                        json_attr["value_bytes_hex"] = GBE_FormatHex(reinterpret_cast<const uint8 *>(attr.value_bytes.data()), attr.value_bytes.size());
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

        // Let the others know, too.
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

        // Let the others know, too.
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

    // Clean up any pending requests we have.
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

    if (is_server && gc_profile == GC_PROFILE_DOTA2) {
        GBE_RestoreSharedDotaLobbyState("on_client_connected");

        const uint64 connected_steam_id = steam_id.ConvertToUint64();
        const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
        if (gc_initialized && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && connected_steam_id != 0 && connected_steam_id == owner_steam_id) {
            if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "ignoring owner reconnect for suppressed abandoned lobby steam_id=%llu lobby_id=%llu state=%u game_state=%u",
                    static_cast<unsigned long long>(connected_steam_id),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                return;
            }
            if (!GBE_local_lobby.owner_connected) {
                GBE_local_lobby.owner_connected = true;
                GBE_PublishSharedDotaLobbyState("owner_connected");
            }
        } else if (gc_initialized && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && connected_steam_id != 0) {
            if (GBE_SetDotaLobbyMemberConnected(connected_steam_id, true)) {
                GBE_PublishSharedDotaLobbyState("member_connected");
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "marked Dota lobby member connected steam_id=%llu lobby_id=%llu state=%u game_state=%u members=%zu",
                    static_cast<unsigned long long>(connected_steam_id),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    GBE_local_lobby.members.size()
                );
            }
        }
    }

    if (gc_initialized) {
        request_user_items(steam_id, generate_steam_api_call_id(), true);
    }
}

void Steam_Game_Coordinator::on_client_disconnected(CSteamID steam_id)
{
    if (!steam_id.BIndividualAccount())
        return;

    bool suppress_user_item_unsubscribe = false;
    if (is_server && gc_profile == GC_PROFILE_DOTA2) {
        const uint64 disconnected_steam_id = steam_id.ConvertToUint64();
        const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();

        // In PostGame (state >= 3), do NOT publish shared state for disconnect
        // events.  The 7004 signout finalize path handles PostGame cleanup.
        // Re-publishing state=3 here would race with finalize and leave stale
        // shared state that causes an initialize_gc adopt loop.
        const bool postgame_suppress_publish = GBE_local_lobby.state >= 3u;

        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && disconnected_steam_id != 0 && disconnected_steam_id == owner_steam_id) {
            GBE_local_lobby.owner_connected = false;
            if (!postgame_suppress_publish)
                GBE_PublishSharedDotaLobbyState("owner_disconnected");

            suppress_user_item_unsubscribe = true;
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "preserving owner inventory cache across dota reconnect steam_id=%llu lobby_id=%llu state=%u game_state=%u launch_phase=%s abandon_postgame=%u postgame_suppress=%u",
                static_cast<unsigned long long>(disconnected_steam_id),
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
                GBE_local_lobby.abandon_postgame_active ? 1u : 0u,
                postgame_suppress_publish ? 1u : 0u
            );
        } else if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && disconnected_steam_id != 0) {
            if (GBE_SetDotaLobbyMemberConnected(disconnected_steam_id, false)) {
                if (!postgame_suppress_publish)
                    GBE_PublishSharedDotaLobbyState("member_disconnected");
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "marked Dota lobby member disconnected steam_id=%llu lobby_id=%llu state=%u game_state=%u members=%zu postgame_suppress=%u",
                    static_cast<unsigned long long>(disconnected_steam_id),
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    GBE_local_lobby.members.size(),
                    postgame_suppress_publish ? 1u : 0u
                );
            }
        }
    }

    if (!suppress_user_item_unsubscribe)
        remove_user_items(steam_id);
}

void Steam_Game_Coordinator::GBE_PushDotaLoginSyncMessages()
{
    if (GBE_dota_login_sync_sent)
        return;

    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint32 account_id = settings->get_local_steam_id().GetAccountID();

    std::string cache_subscribed_message;
    if (!GBE_BuildDotaDirectReplayMessage(
            GBE_kDotaCacheSubscribedTemplate,
            sizeof(GBE_kDotaCacheSubscribedTemplate),
            account_id,
            steam_id,
            true,
            true,
            false,
            0,
            24u,
            24u,
            0,
            "login cache subscribed template",
            cache_subscribed_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed to build CacheSubscribed replay steamid=%llu accountid=%u", static_cast<unsigned long long>(steam_id), account_id);
        return;
    }

    if (!GBE_PatchDotaLoginCacheSubscribedInventory(cache_subscribed_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed patching login CacheSubscribed inventory steamid=%llu accountid=%u", static_cast<unsigned long long>(steam_id), account_id);
    }

    GBE_dota_login_sync_sent = true;
    GBE_GC_DebugLog("GC_DOTA_SYNC", "queueing CacheSubscribed replay size=%zu steamid=%llu accountid=%u", cache_subscribed_message.size(), static_cast<unsigned long long>(steam_id), account_id);
    push_incoming_now(24u | GBE_kProtoMask, cache_subscribed_message);
}

static bool GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplayImpl(
    uint64 steam_id,
    uint32 account_id,
    uint64 lobby_id,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::string &pass_key,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool rewrite_runtime_fields,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    std::string &message)
{
    if (steam_id == 0 || account_id == 0 || lobby_id == 0)
        return false;

    if (!GBE_BuildDotaDirectReplayMessage(
            GBE_kDotaPracticeLobbyCacheSubscribedTemplate,
            sizeof(GBE_kDotaPracticeLobbyCacheSubscribedTemplate),
            account_id,
            steam_id,
            false,
            false,
            false,
            0,
            7038u,
            24u,
            0,
            "practice lobby cache template",
            message)) {
        return false;
    }

    if (!GBE_PatchDotaLobbyTemplateIdentifiers(message, account_id, steam_id, lobby_id))
        return false;

    return GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
        message,
        account_id,
        steam_id,
        lobby_id,
        rewrite_runtime_fields,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        members,
        rewrite_2015,
        extra_startup_account_id,
        pass_key);
}

bool Steam_Game_Coordinator::GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplay(const std::string &player_name, std::string &message)
{
    GBE_LocalLobby lobby{};
    if (!GBE_CaptureCurrentDotaLobbyState("cache_template_replay", lobby))
        return false;

    return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplay(lobby, player_name, message);
}

bool Steam_Game_Coordinator::GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplay(const GBE_LocalLobby &lobby, const std::string &player_name, std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GBE_GetDotaLobbyOwnerAccountId();

    return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplayImpl(
        owner_steam_id,
        owner_account_id,
        lobby.lobby_id,
        lobby.state,
        lobby.game_state,
        lobby.server_id,
        lobby.match_id,
        lobby.game_start_time,
        lobby.connect,
        player_name,
        lobby.room_name,
        lobby.game_mode,
        lobby.server_region,
        lobby.lan,
        lobby.lan_host_ping_location,
        lobby.allow_cheats,
        lobby.fill_with_bots,
        lobby.allow_spectating,
        lobby.visibility,
        lobby.bot_difficulty_radiant,
        lobby.bot_difficulty_dire,
        lobby.bot_radiant,
        lobby.bot_dire,
        lobby.owner_team,
        lobby.owner_slot,
        lobby.owner_hero_id,
        lobby.pass_key,
        lobby.members,
        false,
        false,
        owner_account_id,
        message);
}

static bool GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayloadImpl(
    uint64 steam_id,
    uint64 lobby_id,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message)
{
    if (steam_id == 0 || lobby_id == 0)
        return false;

    return GBE_BuildDotaPracticeLobbyCacheSubscribedPayload(
        steam_id,
        lobby_id,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        members,
        has_broadcast_channel,
        broadcast_channel_id,
        broadcast_country_code,
        broadcast_description,
        broadcast_language_code,
        pass_key,
        extra_startup_account_id,
        message);
}

bool Steam_Game_Coordinator::GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayload(const std::string &player_name, std::string &message)
{
    GBE_LocalLobby lobby{};
    if (!GBE_CaptureCurrentDotaLobbyState("cache_payload", lobby))
        return false;

    return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayload(lobby, player_name, message);
}

bool Steam_Game_Coordinator::GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayload(const GBE_LocalLobby &lobby, const std::string &player_name, std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GBE_GetDotaLobbyOwnerAccountId();

    return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayloadImpl(
        owner_steam_id,
        lobby.lobby_id,
        lobby.state,
        lobby.game_state,
        lobby.server_id,
        lobby.match_id,
        lobby.game_start_time,
        lobby.connect,
        player_name,
        lobby.room_name,
        lobby.game_mode,
        lobby.server_region,
        lobby.lan,
        lobby.lan_host_ping_location,
        lobby.allow_cheats,
        lobby.fill_with_bots,
        lobby.allow_spectating,
        lobby.visibility,
        lobby.bot_difficulty_radiant,
        lobby.bot_difficulty_dire,
        lobby.bot_radiant,
        lobby.bot_dire,
        lobby.owner_team,
        lobby.owner_slot,
        lobby.owner_hero_id,
        lobby.members,
        lobby.has_broadcast_channel,
        lobby.broadcast_channel_id,
        lobby.broadcast_country_code,
        lobby.broadcast_description,
        lobby.broadcast_language_code,
        lobby.pass_key,
        owner_account_id,
        message);
}

bool Steam_Game_Coordinator::GBE_BuildCurrentDotaPracticeLobbyDetailsUpdate(const GBE_LocalLobby &lobby, const std::string &player_name, std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GBE_GetDotaLobbyOwnerAccountId();

    return GBE_BuildDotaPracticeLobbyDetailsUpdatePayload(
        owner_steam_id,
        owner_account_id,
        lobby.lobby_id,
        lobby.state,
        lobby.game_state,
        lobby.server_id,
        lobby.match_id,
        lobby.game_start_time,
        lobby.connect,
        player_name,
        lobby.room_name,
        lobby.game_mode,
        lobby.server_region,
        lobby.lan,
        lobby.lan_host_ping_location,
        lobby.allow_cheats,
        lobby.fill_with_bots,
        lobby.allow_spectating,
        lobby.visibility,
        lobby.bot_difficulty_radiant,
        lobby.bot_difficulty_dire,
        lobby.bot_radiant,
        lobby.bot_dire,
        lobby.owner_team,
        lobby.owner_slot,
        lobby.owner_hero_id,
        lobby.members,
        lobby.has_broadcast_channel,
        lobby.broadcast_channel_id,
        lobby.broadcast_country_code,
        lobby.broadcast_description,
        lobby.broadcast_language_code,
        lobby.pass_key,
        message);
}
bool Steam_Game_Coordinator::GBE_TryQueueDotaPrelaunch021(const char *note, uint32 trigger_emsg, uint64 source_job)
{
    GBE_LocalLobby wait_for_players_lobby = GBE_local_lobby;
    wait_for_players_lobby.state = 2u;
    wait_for_players_lobby.game_state = 1u;

    std::string wait_for_players_message;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(wait_for_players_lobby, GBE_local_lobby.owner_name, wait_for_players_message, is_server))
        return false;

    push_incoming_now(
        GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
        wait_for_players_message,
        true,
        wait_for_players_lobby.state,
        wait_for_players_lobby.game_state);
    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "replying req=%u resp=%u source_job=%llu size=%zu note=%s apply_state=%u apply_game_state=%u source=runtime",
        trigger_emsg,
        GBE_kDotaPracticeLobbyDetailsUpdate,
        static_cast<unsigned long long>(source_job),
        wait_for_players_message.size(),
        note ? note : "unknown",
        wait_for_players_lobby.state,
        wait_for_players_lobby.game_state
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_SetDotaLobbyMemberConnected(uint64 steam_id, bool connected)
{
    if (steam_id == 0ull)
        return false;

    bool changed = false;
    if (steam_id == GBE_local_lobby.owner_steam_id && GBE_local_lobby.owner_connected != connected) {
        GBE_local_lobby.owner_connected = connected;
        changed = true;
    }

    for (GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id != steam_id)
            continue;
        if (member.connected != connected) {
            member.connected = connected;
            changed = true;
        }
        // Clear leaver_status when player reconnects
        if (connected && member.leaver_status != 0u) {
            member.leaver_status = 0u;
            changed = true;
        }
        return changed;
    }

    if (connected && steam_id != GBE_local_lobby.owner_steam_id) {
        GBE_DotaLobbyMemberState member{};
        member.steam_id = steam_id;
        member.account_id = CSteamID((uint64)steam_id).GetAccountID();
        member.team = GBE_kDotaTeamPlayerPool;
        member.connected = true;
        GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, member);
        return true;
    }

    return changed;
}

bool Steam_Game_Coordinator::GBE_ShouldHoldDotaLanLaunchForRemoteMembers(uint32 next_game_state, uint32 *remote_count_out, uint32 *connected_remote_count_out) const
{
    if (remote_count_out)
        *remote_count_out = 0u;
    if (connected_remote_count_out)
        *connected_remote_count_out = 0u;

    if (next_game_state < 2u)
        return false;
    if (!GBE_local_lobby.active || GBE_local_lobby.state != 2u || GBE_local_lobby.match_id == 0ull)
        return false;
    if (GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_local_lobby.connect) == 0u && !GBE_local_lobby.lan)
        return false;

    uint32 remote_count = 0u;
    uint32 connected_remote_count = 0u;
    const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
    for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id == 0ull || member.steam_id == owner_steam_id)
            continue;
        ++remote_count;
        if (member.connected)
            ++connected_remote_count;
    }

    if (remote_count_out)
        *remote_count_out = remote_count;
    if (connected_remote_count_out)
        *connected_remote_count_out = connected_remote_count;

    return remote_count != 0u && connected_remote_count < remote_count;
}

bool Steam_Game_Coordinator::GBE_TryQueueDotaRuntimeLobbyDetailsUpdate(const char *note, uint32 trigger_emsg, uint64 source_job, uint32 next_state, uint32 next_game_state, double delay)
{
    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "skipping runtime lobby update for suppressed abandoned lobby req=%u source_job=%llu note=%s lobby_id=%llu state=%u game_state=%u next_state=%u next_game_state=%u",
            trigger_emsg,
            static_cast<unsigned long long>(source_job),
            note ? note : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            next_state,
            next_game_state
        );
        return false;
    }

    GBE_LocalLobby next_lobby = GBE_local_lobby;
    next_lobby.state = next_state;
    next_lobby.game_state = next_game_state;

    auto queue_details_update = [&](Steam_Game_Coordinator *target) -> bool {
        if (!target || target->gc_profile != GC_PROFILE_DOTA2)
            return false;

        std::string response_message;
        if (!target->GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(next_lobby, target->GBE_GetDotaLobbyOwnerName(), response_message, target->is_server))
            return false;

        if (delay > 0.0) {
            target->push_incoming(
                GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
                response_message,
                delay,
                true,
                next_lobby.state,
                next_lobby.game_state);
        } else {
            target->push_incoming_now(
                GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
                response_message,
                true,
                next_lobby.state,
                next_lobby.game_state);
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s apply_state=%u apply_game_state=%u delay=%.3f source=runtime target=%p",
            trigger_emsg,
            GBE_kDotaPracticeLobbyDetailsUpdate,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            note ? note : "unknown",
            next_lobby.state,
            next_lobby.game_state,
            delay,
            static_cast<void *>(target)
        );

        return true;
    };

    if (!queue_details_update(this))
        return false;

    if (is_server && GBE_local_lobby.state == 2u && GBE_local_lobby.game_state >= 1u) {
        if (delay > 0.0) {
            Steam_Client *steam_client = get_steam_client();
            Steam_Game_Coordinator *client_target = steam_client ? steam_client->steam_game_coordinator : nullptr;
            if (client_target && client_target != this)
                queue_details_update(client_target);
        } else {
            GBE_PushDotaLaunchStateToClientPeer(note ? note : "runtime_lobby_update");
        }
    }

    return true;
}

bool Steam_Game_Coordinator::GBE_HasDotaLaunchServerSetupSync() const
{
    return
        GBE_local_lobby.active &&
        GBE_local_lobby.lobby_id != 0 &&
        GBE_local_lobby.match_id != 0 &&
        GBE_local_lobby.game_start_time != 0 &&
        !GBE_local_lobby.connect.empty();
}

void Steam_Game_Coordinator::GBE_MarkDotaLaunchPhase(uint32 phase, const char *reason)
{
    if (GBE_local_lobby.launch_phase >= phase)
        return;

    const uint32 previous_phase = GBE_local_lobby.launch_phase;
    GBE_local_lobby.launch_phase = phase;
    GBE_PublishSharedDotaLobbyState(reason ? reason : "launch_phase");
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "advanced launch phase reason=%s lobby_id=%llu state=%u game_state=%u previous=%s next=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        GBE_DescribeDotaLaunchPhase(previous_phase),
        GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase)
    );
}

bool Steam_Game_Coordinator::GBE_TryAdvanceDotaLaunchToRun(const char *note, uint32 trigger_emsg, uint64 source_job, const char *reason)
{
    if (!GBE_HasDotaLaunchServerSetupSync())
        return false;

    if (GBE_local_lobby.launch_phase < GBE_kDotaLaunchPhaseSetupSynced)
        return false;

    GBE_MarkDotaLaunchPhase(GBE_kDotaLaunchPhaseRunQueued, reason ? reason : "launch_run_queued");

    return GBE_TryQueueDotaRuntimeLobbyDetailsUpdate(
        note ? note : "runtime packet after launch run gate",
        trigger_emsg,
        source_job,
        2u,
        0u);
}

bool Steam_Game_Coordinator::GBE_CaptureCurrentDotaLobbyState(const char *reason, GBE_LocalLobby &snapshot, bool restore_shared)
{
    if (restore_shared)
        GBE_RestoreSharedDotaLobbyState(reason);

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)
        return false;

    if (GBE_local_lobby.generic_lobby_id != 0) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking) {
            CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
            if (generic_lobby_id.IsLobby()) {
                const std::string generic_lobby_state_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey);
                const std::string generic_lobby_game_state_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey);
                const std::string generic_match_id_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey);
                const std::string generic_server_id_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey);
                const std::string generic_connect = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey);
                const std::string generic_game_start_time_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey);
                const std::string generic_allow_cheats_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey);
                const std::string generic_fill_with_bots_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey);
                const std::string generic_allow_spectating_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey);
                const std::string generic_visibility_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey);
                const std::string generic_bot_difficulty_radiant_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey);
                const std::string generic_bot_difficulty_dire_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey);
                const std::string generic_bot_radiant_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey);
                const std::string generic_bot_dire_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey);
                if (!generic_lobby_state_raw.empty())
                    GBE_local_lobby.state = GBE_ParseUint32OrZero(generic_lobby_state_raw.c_str());
                if (!generic_lobby_game_state_raw.empty())
                    GBE_local_lobby.game_state = GBE_ParseUint32OrZero(generic_lobby_game_state_raw.c_str());
                const uint64 generic_match_id = GBE_ParseUint64OrZero(generic_match_id_raw.c_str());
                if (!generic_match_id_raw.empty() && (generic_match_id != 0ull || GBE_local_lobby.match_id == 0ull))
                    GBE_local_lobby.match_id = generic_match_id;
                const uint64 generic_server_id = GBE_ParseUint64OrZero(generic_server_id_raw.c_str());
                if (!generic_server_id_raw.empty() && (generic_server_id != 0ull || GBE_local_lobby.server_id == 0ull || GBE_local_lobby.match_id == 0ull))
                    GBE_local_lobby.server_id = generic_server_id;

                if (!generic_connect.empty())
                    GBE_local_lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(generic_connect);
                if (!generic_game_start_time_raw.empty())
                    GBE_local_lobby.game_start_time = GBE_ParseUint32OrZero(generic_game_start_time_raw.c_str());
                if (!generic_allow_cheats_raw.empty())
                    GBE_local_lobby.allow_cheats = GBE_ParseUint32OrZero(generic_allow_cheats_raw.c_str()) != 0u;
                if (!generic_fill_with_bots_raw.empty())
                    GBE_local_lobby.fill_with_bots = GBE_ParseUint32OrZero(generic_fill_with_bots_raw.c_str()) != 0u;
                if (!generic_allow_spectating_raw.empty())
                    GBE_local_lobby.allow_spectating = GBE_ParseUint32OrZero(generic_allow_spectating_raw.c_str()) != 0u;
                if (!generic_visibility_raw.empty())
                    GBE_local_lobby.visibility = GBE_ParseUint32OrZero(generic_visibility_raw.c_str());
                if (!generic_bot_difficulty_radiant_raw.empty())
                    GBE_local_lobby.bot_difficulty_radiant = GBE_ParseUint32OrZero(generic_bot_difficulty_radiant_raw.c_str());
                if (!generic_bot_difficulty_dire_raw.empty())
                    GBE_local_lobby.bot_difficulty_dire = GBE_ParseUint32OrZero(generic_bot_difficulty_dire_raw.c_str());
                if (!generic_bot_radiant_raw.empty())
                    GBE_local_lobby.bot_radiant = GBE_ParseUint64OrZero(generic_bot_radiant_raw.c_str());
                if (!generic_bot_dire_raw.empty())
                    GBE_local_lobby.bot_dire = GBE_ParseUint64OrZero(generic_bot_dire_raw.c_str());

                const bool repaired_owner = steam_client->steam_matchmaking->RepairLobbyOwnerIfMissing(generic_lobby_id, reason ? reason : "capture_current_lobby_state");
                if (repaired_owner) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_LOBBY",
                        "[LOBBY] Repaired missing generic lobby owner before Dota snapshot reason=%s dota_lobby_id=%llu generic_lobby_id=%llu",
                        reason ? reason : "capture_current_lobby_state",
                        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id)
                    );
                }
                GBE_AdoptDotaGenericLobbyOwnerIfNeeded(reason ? reason : "capture_current_lobby_state");

                std::vector<GBE_DotaLobbyMemberState> members;
                const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();
                const std::vector<CSteamID> generic_members = steam_client->steam_matchmaking->GetLobbyMemberListSnapshot(generic_lobby_id);
                const bool preserve_launched_lan_members =
                    GBE_local_lobby.lan &&
                    GBE_local_lobby.match_id != 0ull &&
                    GBE_local_lobby.state >= 1u &&
                    !generic_members.empty();
                bool owner_in_generic_members = false;
                for (const CSteamID &member_id : generic_members) {
                    if (!member_id.IsValid())
                        continue;
                    if (member_id.ConvertToUint64() == GBE_local_lobby.owner_steam_id)
                        owner_in_generic_members = true;

                    GBE_DotaLobbyMemberState member{};
                    member.steam_id = member_id.ConvertToUint64();
                    member.account_id = member_id.GetAccountID();
                    member.connected = GBE_local_lobby.state == 3u;
                    if (member.steam_id == GBE_local_lobby.owner_steam_id) {
                        member.account_id = GBE_local_lobby.owner_account_id;
                        member.team = GBE_local_lobby.owner_team;
                        member.slot = GBE_local_lobby.owner_slot;
                        member.hero_id = GBE_local_lobby.owner_hero_id;
                        member.connected = GBE_local_lobby.owner_connected || GBE_local_lobby.state == 3u;
                        if (member.steam_id != local_steam_id) {
                            const char *owner_team_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                            if (!std::string(owner_team_raw ? owner_team_raw : "").empty()) {
                                member.team = GBE_ParseUint32OrZero(owner_team_raw);
                                GBE_local_lobby.owner_team = member.team;
                            }
                            const char *owner_slot_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey);
                            if (!std::string(owner_slot_raw ? owner_slot_raw : "").empty()) {
                                member.slot = GBE_ParseUint32OrZero(owner_slot_raw);
                                GBE_local_lobby.owner_slot = member.slot;
                            }
                            member.hero_id = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                            member.connected = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
                            GBE_local_lobby.owner_hero_id = member.hero_id;
                            GBE_local_lobby.owner_connected = member.connected;
                        }
                    } else {
                        const char *member_team_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                        member.team = std::string(member_team_raw ? member_team_raw : "").empty() ? GBE_kDotaTeamPlayerPool : GBE_ParseUint32OrZero(member_team_raw);
                        member.slot = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey));
                        member.hero_id = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                        member.connected = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
                        if (preserve_launched_lan_members && !member.connected) {
                            for (const GBE_DotaLobbyMemberState &existing : GBE_local_lobby.members) {
                                if (existing.steam_id == member.steam_id && existing.connected) {
                                    member.connected = true;
                                    break;
                                }
                            }
                        }
                    }
                    GBE_UpsertDotaLobbyMember(members, member);
                }

                for (const GBE_DotaLobbyMemberState &existing : GBE_local_lobby.members) {
                    const bool missing_from_generic =
                        existing.steam_id != 0ull &&
                        !GBE_DotaLobbyMembersContainSteamId(members, existing.steam_id);
                    if (generic_members.empty() || existing.steam_id == local_steam_id || (preserve_launched_lan_members && missing_from_generic)) {
                        GBE_DotaLobbyMemberState preserved = existing;
                        if (preserve_launched_lan_members && missing_from_generic && preserved.steam_id != GBE_local_lobby.owner_steam_id)
                            preserved.connected = false;
                        GBE_UpsertDotaLobbyMember(members, preserved);
                    }
                }

                GBE_DotaLobbyMemberState owner{};
                owner.steam_id = GBE_local_lobby.owner_steam_id;
                owner.account_id = GBE_local_lobby.owner_account_id;
                owner.team = GBE_local_lobby.owner_team;
                owner.slot = GBE_local_lobby.owner_slot;
                owner.hero_id = GBE_local_lobby.owner_hero_id;
                owner.connected = GBE_local_lobby.owner_connected || GBE_local_lobby.state == 3u;
                if (owner_in_generic_members || generic_members.empty())
                    GBE_UpsertDotaLobbyMember(members, owner);

                GBE_local_lobby.members = members;
            }
        }
    }

    snapshot = GBE_local_lobby;
    return true;
}

bool Steam_Game_Coordinator::GBE_CaptureCurrentDotaLobbyStateWithPreviousSlots(
    const char *reason,
    const std::vector<GBE_DotaLobbyMemberState> &previous_members,
    uint64 previous_owner_steam_id,
    GBE_LocalLobby &snapshot)
{
    if (!GBE_CaptureCurrentDotaLobbyState(reason, snapshot, false))
        return false;

    const uint64 new_owner_steam_id = GBE_local_lobby.owner_steam_id;
    const size_t before_count = GBE_local_lobby.members.size();
    GBE_PreserveDotaLobbyOwnerTransferSlots(GBE_local_lobby.members, previous_members, previous_owner_steam_id, new_owner_steam_id);
    if (!GBE_DotaLobbyMembersEqual(snapshot.members, GBE_local_lobby.members)) {
        snapshot.members = GBE_local_lobby.members;
        if (is_server)
            GBE_PublishSharedDotaLobbyState(reason ? reason : "owner_transfer_preserve_slots");

        size_t previous_owner_index = 0;
        size_t new_owner_index = 0;
        const bool has_previous_owner_index = GBE_FindDotaLobbyMemberIndex(previous_members, previous_owner_steam_id, previous_owner_index);
        const bool has_new_owner_index = GBE_FindDotaLobbyMemberIndex(GBE_local_lobby.members, new_owner_steam_id, new_owner_index);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Preserved owner transfer member slots reason=%s lobby_id=%llu old_owner=%llu new_owner=%llu old_owner_index=%lld new_owner_index=%lld before_members=%zu after_members=%zu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            static_cast<unsigned long long>(previous_owner_steam_id),
            static_cast<unsigned long long>(new_owner_steam_id),
            has_previous_owner_index ? static_cast<long long>(previous_owner_index) : -1ll,
            has_new_owner_index ? static_cast<long long>(new_owner_index) : -1ll,
            before_count,
            GBE_local_lobby.members.size()
        );
    }

    return true;
}

void Steam_Game_Coordinator::GBE_RecordDotaLobbyCacheSubscriptionState(const std::string &message, const char *reason)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return;

    if (!protomsg.has_owner_soid() || protomsg.owner_soid().type() != 3u || protomsg.owner_soid().id() == 0)
        return;

    if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && protomsg.owner_soid().id() != GBE_local_lobby.lobby_id)
        return;

    GBE_local_lobby.has_cache_version = protomsg.has_version();
    GBE_local_lobby.cache_version = protomsg.has_version() ? protomsg.version() : 0ull;
    GBE_local_lobby.has_cache_service_id = protomsg.has_service_id();
    GBE_local_lobby.cache_service_id = protomsg.has_service_id() ? protomsg.service_id() : 0u;
    GBE_local_lobby.cache_service_list.assign(protomsg.service_list().begin(), protomsg.service_list().end());
    GBE_local_lobby.has_cache_sync_version = protomsg.has_sync_version();
    GBE_local_lobby.cache_sync_version = protomsg.has_sync_version() ? protomsg.sync_version() : 0ull;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "recorded lobby CacheSubscribed metadata reason=%s owner_id=%llu version_present=%u version=%llu service_id_present=%u service_id=%u service_list_count=%zu sync_version_present=%u sync_version=%llu",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(protomsg.owner_soid().id()),
        GBE_local_lobby.has_cache_version ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.cache_version),
        GBE_local_lobby.has_cache_service_id ? 1u : 0u,
        GBE_local_lobby.cache_service_id,
        GBE_local_lobby.cache_service_list.size(),
        GBE_local_lobby.has_cache_sync_version ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.cache_sync_version)
    );

    GBE_LogDotaSOCacheSubscribedSummary("GC_DOTA_SYNC", reason ? reason : "record_cache_subscribed_metadata", message);

    if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0)
        GBE_PublishSharedDotaLobbyState(reason ? reason : "record_cache_subscribed_metadata");
}

void Steam_Game_Coordinator::GBE_PublishSharedDotaLobbyState(const char *reason)
{
    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "publish skipped for suppressed abandoned lobby reason=%s this=%p is_server=%u lobby_id=%llu active=%u state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<void *>(this),
            is_server ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.active ? 1u : 0u,
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        return;
    }

    GBE_shared_dota_lobby_state.valid = true;
    GBE_shared_dota_lobby_state.active = GBE_local_lobby.active;
    GBE_shared_dota_lobby_state.lobby_id = GBE_local_lobby.lobby_id;
    GBE_shared_dota_lobby_state.generic_lobby_id = GBE_local_lobby.generic_lobby_id;
    GBE_shared_dota_lobby_state.has_chat_channel = GBE_local_lobby.has_chat_channel;
    GBE_shared_dota_lobby_state.chat_channel_id = GBE_local_lobby.chat_channel_id;
    GBE_shared_dota_lobby_state.chat_channel_name = GBE_local_lobby.chat_channel_name;
    GBE_shared_dota_lobby_state.chat_channel_type = GBE_local_lobby.chat_channel_type;
    GBE_shared_dota_lobby_state.room_name = GBE_local_lobby.room_name;
    GBE_shared_dota_lobby_state.game_mode = GBE_local_lobby.game_mode;
    GBE_shared_dota_lobby_state.server_region = GBE_local_lobby.server_region;
    GBE_shared_dota_lobby_state.lan = GBE_local_lobby.lan;
    GBE_shared_dota_lobby_state.lan_host_ping_location = GBE_local_lobby.lan_host_ping_location;
    GBE_shared_dota_lobby_state.allow_cheats = GBE_local_lobby.allow_cheats;
    GBE_shared_dota_lobby_state.fill_with_bots = GBE_local_lobby.fill_with_bots;
    GBE_shared_dota_lobby_state.allow_spectating = GBE_local_lobby.allow_spectating;
    GBE_shared_dota_lobby_state.visibility = GBE_local_lobby.visibility;
    GBE_shared_dota_lobby_state.bot_difficulty_radiant = GBE_local_lobby.bot_difficulty_radiant;
    GBE_shared_dota_lobby_state.bot_difficulty_dire = GBE_local_lobby.bot_difficulty_dire;
    GBE_shared_dota_lobby_state.bot_radiant = GBE_local_lobby.bot_radiant;
    GBE_shared_dota_lobby_state.bot_dire = GBE_local_lobby.bot_dire;
    if (is_server) {
        GBE_shared_dota_lobby_state.state = GBE_local_lobby.state;
        GBE_shared_dota_lobby_state.game_state = GBE_local_lobby.game_state;
        GBE_shared_dota_lobby_state.server_id = GBE_local_lobby.server_id;
    } else {
        if (GBE_local_lobby.state > GBE_shared_dota_lobby_state.state)
            GBE_shared_dota_lobby_state.state = GBE_local_lobby.state;
        if (GBE_local_lobby.game_state > GBE_shared_dota_lobby_state.game_state)
            GBE_shared_dota_lobby_state.game_state = GBE_local_lobby.game_state;
        if (GBE_local_lobby.server_id != 0)
            GBE_shared_dota_lobby_state.server_id = GBE_local_lobby.server_id;
    }
    GBE_shared_dota_lobby_state.match_id = GBE_local_lobby.match_id;
    GBE_shared_dota_lobby_state.owner_steam_id = GBE_local_lobby.owner_steam_id;
    GBE_shared_dota_lobby_state.owner_account_id = GBE_local_lobby.owner_account_id;
    GBE_shared_dota_lobby_state.owner_name = GBE_local_lobby.owner_name;
    GBE_shared_dota_lobby_state.connect = GBE_local_lobby.connect;
    GBE_shared_dota_lobby_state.game_start_time = GBE_local_lobby.game_start_time;
    GBE_shared_dota_lobby_state.owner_team = GBE_local_lobby.owner_team;
    GBE_shared_dota_lobby_state.owner_slot = GBE_local_lobby.owner_slot;
    GBE_shared_dota_lobby_state.owner_hero_id = GBE_local_lobby.owner_hero_id;
    GBE_shared_dota_lobby_state.owner_connected = GBE_local_lobby.owner_connected;
    GBE_shared_dota_lobby_state.members = GBE_local_lobby.members;
    GBE_shared_dota_lobby_state.launch_phase = GBE_local_lobby.launch_phase;
    GBE_shared_dota_lobby_state.launch_4511_seen = GBE_local_lobby.launch_4511_seen;
    GBE_shared_dota_lobby_state.has_broadcast_channel = GBE_local_lobby.has_broadcast_channel;
    GBE_shared_dota_lobby_state.broadcast_channel_id = GBE_local_lobby.broadcast_channel_id;
    GBE_shared_dota_lobby_state.broadcast_country_code = GBE_local_lobby.broadcast_country_code;
    GBE_shared_dota_lobby_state.broadcast_description = GBE_local_lobby.broadcast_description;
    GBE_shared_dota_lobby_state.broadcast_language_code = GBE_local_lobby.broadcast_language_code;
    GBE_shared_dota_lobby_state.pass_key = GBE_local_lobby.pass_key;
    GBE_shared_dota_lobby_state.has_cache_version = GBE_local_lobby.has_cache_version;
    GBE_shared_dota_lobby_state.cache_version = GBE_local_lobby.cache_version;
    GBE_shared_dota_lobby_state.has_cache_service_id = GBE_local_lobby.has_cache_service_id;
    GBE_shared_dota_lobby_state.cache_service_id = GBE_local_lobby.cache_service_id;
    GBE_shared_dota_lobby_state.cache_service_list = GBE_local_lobby.cache_service_list;
    GBE_shared_dota_lobby_state.has_cache_sync_version = GBE_local_lobby.has_cache_sync_version;
    GBE_shared_dota_lobby_state.cache_sync_version = GBE_local_lobby.cache_sync_version;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "published shared lobby this=%p shared_lobby=%p reason=%s active=%u lobby_id=%llu generic_lobby_id=%llu match_id=%llu owner_steam_id=%llu owner_account_id=%u state=%u game_state=%u launch_phase=%s team=%u slot=%u connect=%s",
        static_cast<void *>(this),
        static_cast<void *>(&GBE_shared_dota_lobby_state),
        reason ? reason : "unknown",
        GBE_local_lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(GBE_local_lobby.owner_steam_id),
        GBE_local_lobby.owner_account_id,
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
        GBE_local_lobby.owner_team,
        GBE_local_lobby.owner_slot,
        GBE_local_lobby.connect.c_str()
    );

    if (is_server)
        GBE_PublishDotaPracticeLobbyMetadata(reason ? reason : "shared_lobby_state");
}

bool Steam_Game_Coordinator::GBE_MaybeNotifyDotaPracticeLobbyMembersChanged(const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2)
        return false;
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0)
        return false;
    if (GBE_local_lobby.state > 2u)
        return false;

    const std::vector<GBE_DotaLobbyMemberState> previous_members = GBE_local_lobby.members;
    const uint64 previous_owner_steam_id = GBE_local_lobby.owner_steam_id;
    const uint32 previous_owner_account_id = GBE_local_lobby.owner_account_id;
    const std::string previous_owner_name = GBE_local_lobby.owner_name;
    const uint32 previous_state = GBE_local_lobby.state;
    const uint32 previous_game_state = GBE_local_lobby.game_state;
    const uint64 previous_match_id = GBE_local_lobby.match_id;
    const uint64 previous_server_id = GBE_local_lobby.server_id;
    const std::string previous_connect = GBE_local_lobby.connect;
    const uint32 previous_game_start_time = GBE_local_lobby.game_start_time;
    const std::string previous_room_name = GBE_local_lobby.room_name;
    const uint32 previous_game_mode = GBE_local_lobby.game_mode;
    const uint32 previous_server_region = GBE_local_lobby.server_region;
    const std::string previous_lan_host_ping_location = GBE_local_lobby.lan_host_ping_location;
    const bool previous_allow_cheats = GBE_local_lobby.allow_cheats;
    const bool previous_fill_with_bots = GBE_local_lobby.fill_with_bots;
    const bool previous_allow_spectating = GBE_local_lobby.allow_spectating;
    const std::string previous_pass_key = GBE_local_lobby.pass_key;
    const uint32 previous_visibility = GBE_local_lobby.visibility;
    const uint32 previous_bot_difficulty_radiant = GBE_local_lobby.bot_difficulty_radiant;
    const uint32 previous_bot_difficulty_dire = GBE_local_lobby.bot_difficulty_dire;
    const uint64 previous_bot_radiant = GBE_local_lobby.bot_radiant;
    const uint64 previous_bot_dire = GBE_local_lobby.bot_dire;
    GBE_LocalLobby lobby{};
    if (!GBE_CaptureCurrentDotaLobbyStateWithPreviousSlots(reason ? reason : "generic_lobby_members_changed", previous_members, previous_owner_steam_id, lobby))
        return false;
    const bool owner_changed =
        previous_owner_steam_id != GBE_local_lobby.owner_steam_id ||
        previous_owner_account_id != GBE_local_lobby.owner_account_id ||
        previous_owner_name != GBE_local_lobby.owner_name;
    const bool runtime_changed =
        previous_state != GBE_local_lobby.state ||
        previous_game_state != GBE_local_lobby.game_state ||
        previous_match_id != GBE_local_lobby.match_id ||
        previous_server_id != GBE_local_lobby.server_id ||
        previous_connect != GBE_local_lobby.connect ||
        previous_game_start_time != GBE_local_lobby.game_start_time;
    const bool settings_changed =
        previous_room_name != GBE_local_lobby.room_name ||
        previous_game_mode != GBE_local_lobby.game_mode ||
        previous_server_region != GBE_local_lobby.server_region ||
        previous_lan_host_ping_location != GBE_local_lobby.lan_host_ping_location ||
        previous_allow_cheats != GBE_local_lobby.allow_cheats ||
        previous_fill_with_bots != GBE_local_lobby.fill_with_bots ||
        previous_allow_spectating != GBE_local_lobby.allow_spectating ||
        previous_pass_key != GBE_local_lobby.pass_key ||
        previous_visibility != GBE_local_lobby.visibility ||
        previous_bot_difficulty_radiant != GBE_local_lobby.bot_difficulty_radiant ||
        previous_bot_difficulty_dire != GBE_local_lobby.bot_difficulty_dire ||
        previous_bot_radiant != GBE_local_lobby.bot_radiant ||
        previous_bot_dire != GBE_local_lobby.bot_dire;
    std::vector<GBE_DotaLobbyMemberState> joined_members;
    for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id == 0ull)
            continue;
        bool existed = false;
        for (const GBE_DotaLobbyMemberState &previous_member : previous_members) {
            if (previous_member.steam_id == member.steam_id) {
                existed = true;
                break;
            }
        }
        if (!existed)
            joined_members.push_back(member);
    }
    if (!owner_changed && !runtime_changed && !settings_changed && GBE_DotaLobbyMembersEqual(previous_members, GBE_local_lobby.members))
        return false;

    // When lobby member state changes on the client during pre-game
    // (game_state == 0), clear the direct-connect callback dedup signature
    // and allow the private lobby snapshot to be replayed.  This ensures that
    // GameServerChangeRequested_t is re-sent with the real IP address when the
    // lobby state transitions during initial match setup.
    //
    // During an active match (game_state >= 1), do NOT clear the signature.
    // The host sends member-change updates continuously (e.g. when a player
    // disconnects), and clearing the signature would allow every subsequent
    // queued_state apply to re-fire GameServerChangeRequested_t, causing an
    // automatic reconnect loop.  Manual reconnect uses restore_client_runtime
    // which has its own signature-clearing logic (line ~11336-11350).
    if (!is_server && !GBE_DotaLobbyMembersEqual(previous_members, GBE_local_lobby.members) && GBE_local_lobby.game_state == 0u) {
        GBE_last_dota_direct_connect_callback_signature.clear();
        GBE_dota_private_lobby_snapshot_replayed = false;
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "cleared direct connect signature and snapshot replay flag on member change reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
    }

    if (is_server)
        GBE_PublishSharedDotaLobbyState(reason ? reason : "generic_lobby_members_changed");

    // PLAYER-side PostGame cleanup: when a non-server client GC detects that the
    // generic lobby state transitioned from in-game (state < 3) to PostGame
    // (state >= 3), clear shared state, Rich Presence, and push CacheUnsubscribed.
    // The HOST's server GC handles this via 7004 signout; the PLAYER has no such
    // path and must rely on observing the generic lobby metadata change.
    //
    // IMPORTANT: On the HOST machine, the client GC is also !is_server and will
    // see this same state transition (because the server GC just published state=3
    // to generic lobby metadata).  We must NOT run PLAYER cleanup on the HOST's
    // client GC -- that would invalidate shared state before the server GC's
    // normal signout finalize path can use it.  Detect this by checking whether
    // a server GC exists in this process and owns the same lobby.
    bool host_has_active_server_gc = false;
    {
        Steam_Client *sc = get_steam_client();
        if (sc && sc->steam_gameserver_game_coordinator) {
            host_has_active_server_gc = sc->steam_gameserver_game_coordinator->GBE_HasActiveServerLobby(GBE_local_lobby.lobby_id);
        }
    }
    if (!is_server && host_has_active_server_gc && previous_state < 3u && GBE_local_lobby.state >= 3u) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Skipping PLAYER PostGame cleanup on HOST client GC: server GC owns lobby LobbyID=%llu state=%u reason=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            reason ? reason : "generic_lobby_members_changed"
        );
    }
    if (!is_server && !host_has_active_server_gc && previous_state < 3u && GBE_local_lobby.state >= 3u && GBE_local_lobby.lobby_id != 0) {
        const uint64 cleaning_lobby_id = GBE_local_lobby.lobby_id;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] PLAYER PostGame cleanup: generic lobby transitioned to state=%u game_state=%u LobbyID=%llu reason=%s",
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(cleaning_lobby_id),
            reason ? reason : "generic_lobby_members_changed"
        );

        // Send a final msg 26 with PostGame state so Dota sees the transition
        std::string postgame_response_26;
        if (GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(lobby, GBE_GetDotaLobbyOwnerName(), postgame_response_26, true)) {
            push_incoming_now(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, postgame_response_26);
        }

        // Clear Rich Presence
        GBE_ClearDotaPracticeLobbyLaunchRichPresence();

        // Reset local lobby and invalidate shared state
        GBE_ResetDotaPracticeLobbyLaunchPeripheralState();
        GBE_local_lobby = GBE_LocalLobby{};
        GBE_shared_dota_lobby_state = GBE_SharedDotaLobbyState{};
        GBE_last_dota_launch_state_pushed_game_state = 0;

        // Push CacheUnsubscribed (msg 25) so Dota knows the lobby SO is gone
        std::string response_25;
        if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(cleaning_lobby_id, response_25)) {
            push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "PLAYER PostGame: pushed CacheUnsubscribed lobby_id=%llu size=%zu",
                static_cast<unsigned long long>(cleaning_lobby_id),
                response_25.size()
            );
        }

        if (settings && settings->get_lobby().ConvertToUint64() != 0)
            settings->set_lobby(k_steamIDNil);

        return true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Detected generic lobby member/owner/runtime/settings change LobbyID=%llu generic_lobby_id=%llu old_members=%zu new_members=%zu old_owner=%llu new_owner=%llu old_state=%u new_state=%u old_game_state=%u new_game_state=%u old_server_id=%llu new_server_id=%llu old_connect=%s new_connect=%s settings_changed=%u old_cheats=%u new_cheats=%u reason=%s",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        previous_members.size(),
        GBE_local_lobby.members.size(),
        static_cast<unsigned long long>(previous_owner_steam_id),
        static_cast<unsigned long long>(GBE_local_lobby.owner_steam_id),
        previous_state,
        GBE_local_lobby.state,
        previous_game_state,
        GBE_local_lobby.game_state,
        static_cast<unsigned long long>(previous_server_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        previous_connect.c_str(),
        GBE_local_lobby.connect.c_str(),
        settings_changed ? 1u : 0u,
        previous_allow_cheats ? 1u : 0u,
        GBE_local_lobby.allow_cheats ? 1u : 0u,
        reason ? reason : "generic_lobby_members_changed"
    );

    const uint64 local_steam_id = settings ? settings->get_local_steam_id().ConvertToUint64() : 0ull;
    const bool lan_launch_active =
        GBE_local_lobby.lan &&
        GBE_local_lobby.match_id != 0ull;

    std::string response_26;
    const bool sent_details_update = GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(lobby, GBE_GetDotaLobbyOwnerName(), response_26, is_server || lan_launch_active);
    if (sent_details_update) {
        const bool peer_lan_direct_launch =
            local_steam_id != 0ull &&
            GBE_local_lobby.owner_steam_id != 0ull &&
            local_steam_id != GBE_local_lobby.owner_steam_id &&
            GBE_local_lobby.lan &&
            GBE_local_lobby.match_id != 0ull &&
            GBE_local_lobby.state == 2u &&
            GBE_local_lobby.server_id == 0ull &&
            GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_GetDotaPracticeLobbyFirstConnectEndpoint(GBE_local_lobby.connect)) != 0u;

        if (peer_lan_direct_launch) {
            GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "generic_lobby_peer_lan_direct_launch");
        } else {
            push_incoming_now(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_26);
            if (runtime_changed)
                GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "generic_lobby_runtime_changed");
        }
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] %s direct 26 details update from preserved member snapshot LobbyID=%llu reason=%s size=%zu body_prefix=%s",
            peer_lan_direct_launch ? "Suppressed peer LAN" : "Sent",
            static_cast<unsigned long long>(lobby.lobby_id),
            reason ? reason : "generic_lobby_members_changed",
            response_26.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_26.data()), response_26.size(), 32).c_str()
        );
    } else {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed building preserved member snapshot 26 details update for LobbyID=%llu reason=%s",
            static_cast<unsigned long long>(lobby.lobby_id),
            reason ? reason : "generic_lobby_members_changed"
        );
    }

    if (GBE_local_lobby.has_chat_channel && GBE_local_lobby.chat_channel_id != 0) {
        for (const GBE_DotaLobbyMemberState &joined_member : joined_members) {
            std::string joined_name;
            Steam_Client *steam_client = get_steam_client();
            if (steam_client && steam_client->steam_matchmaking && GBE_local_lobby.generic_lobby_id != 0ull) {
                const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(
                    CSteamID((uint64)GBE_local_lobby.generic_lobby_id),
                    CSteamID((uint64)joined_member.steam_id),
                    GBE_kDotaGenericLobbyMemberNameKey);
                if (generic_name && generic_name[0] != '\0')
                    joined_name = generic_name;
            }
            if (joined_name.empty() && steam_client && steam_client->steam_friends) {
                const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(CSteamID((uint64)joined_member.steam_id));
                if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                    joined_name = friend_name;
            }
            if (joined_name.empty())
                joined_name = "Lobby Member";

            std::string response_7013;
            if (GBE_BuildDotaOtherJoinedChannelPayload(GBE_local_lobby.chat_channel_id, joined_name, joined_member.steam_id, response_7013)) {
                push_incoming_now(GBE_kDotaOtherJoinedChannel | GBE_kProtoMask, response_7013);
                GBE_GC_DebugLog(
                    "GC_DOTA_LOBBY",
                    "[LOBBY] Sent 7013 other joined channel LobbyID=%llu channel_id=%llu steam_id=%llu name=%s reason=%s",
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
                    static_cast<unsigned long long>(joined_member.steam_id),
                    joined_name.c_str(),
                    reason ? reason : "generic_lobby_members_changed"
                );
            }
        }
    }

    if (GBE_local_lobby.has_chat_channel && GBE_local_lobby.chat_channel_id != 0) {
        GBE_LocalLobby chat_snapshot = lobby;
        chat_snapshot.members.clear();
        for (const GBE_DotaLobbyMemberState &member : lobby.members) {
            if (member.steam_id != 0ull)
                chat_snapshot.members.push_back(member);
        }

        std::string response_7010;
        if (GBE_BuildDotaJoinChatChannelResponsePayload(
                settings->get_local_steam_id().ConvertToUint64(),
                chat_snapshot.generic_lobby_id,
                chat_snapshot.chat_channel_id,
                chat_snapshot.chat_channel_name,
                std::string(settings->get_local_name()),
                chat_snapshot.members,
                chat_snapshot.owner_steam_id,
                chat_snapshot.owner_name,
                chat_snapshot.chat_channel_type,
                response_7010)) {
            push_incoming_now(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010);
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Refreshed chat channel members after lobby member change LobbyID=%llu channel_id=%llu members=%zu reason=%s",
                static_cast<unsigned long long>(chat_snapshot.lobby_id),
                static_cast<unsigned long long>(chat_snapshot.chat_channel_id),
                chat_snapshot.members.size(),
                reason ? reason : "generic_lobby_members_changed"
            );
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Failed refreshing chat channel members after lobby member change LobbyID=%llu channel_id=%llu reason=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
                reason ? reason : "generic_lobby_members_changed"
            );
        }
    }

    return sent_details_update;
}

bool Steam_Game_Coordinator::GBE_MaybeHandleDotaPracticeLobbyKicked(const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2)
        return false;
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0)
        return false;
    const bool after_chat_leave = std::strcmp(reason ? reason : "", "7272_leave_chat") == 0;
    if (!GBE_local_lobby.has_chat_channel && !after_chat_leave)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return false;

    const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();
    const std::vector<CSteamID> generic_members = steam_client->steam_matchmaking->GetLobbyMemberListSnapshot(generic_lobby_id);
    bool still_in_generic_lobby = false;
    for (const CSteamID &member_id : generic_members) {
        if (member_id.ConvertToUint64() == local_steam_id) {
            still_in_generic_lobby = true;
            break;
        }
    }
    if (still_in_generic_lobby) {
        GBE_local_lobby.seen_local_in_generic_lobby = true;
        GBE_local_lobby.kicked_suppressed_logged = false;
        GBE_local_lobby.owner_adoption_suppressed_logged = false;
        return false;
    }

    if (!GBE_local_lobby.seen_local_in_generic_lobby) {
        if (!GBE_local_lobby.waiting_join_confirmation_logged) {
            GBE_local_lobby.waiting_join_confirmation_logged = true;
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Waiting for generic lobby join confirmation before treating local user as kicked. LobbyID=%llu generic_lobby_id=%llu reason=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
                reason ? reason : "generic_lobby_members_changed"
            );
        }
        return false;
    }

    // During a launched LAN game, the generic lobby member list can become empty
    // because the underlying P2P connection was lost (e.g. sleep/hibernate).
    // This does NOT mean the user was actually kicked by the lobby leader.
    // The real game connection uses steamnetworkingsockets.dll and can survive
    // or reconnect independently. Suppress the kicked detection here.
    // EXCEPTION: If the lobby has reached PostGame (state >= 3), the game is over
    // and the host legitimately destroyed the lobby. Do NOT suppress in that case.
    if (GBE_local_lobby.lan &&
        GBE_local_lobby.state >= 2u &&
        GBE_local_lobby.state < 3u &&
        GBE_local_lobby.match_id != 0ull &&
        !GBE_local_lobby.connect.empty()) {
        if (!GBE_local_lobby.kicked_suppressed_logged) {
            GBE_local_lobby.kicked_suppressed_logged = true;
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Suppressed kicked detection during launched LAN game (generic lobby member loss from P2P disconnect). "
                "LobbyID=%llu generic_lobby_id=%llu state=%u game_state=%u match_id=%llu connect=%s reason=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                static_cast<unsigned long long>(GBE_local_lobby.match_id),
                GBE_local_lobby.connect.c_str(),
                reason ? reason : "generic_lobby_members_changed"
            );
        }
        return false;
    }

    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 payload after practice lobby kick LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
        return true;
    }

    std::string response_7102;
    if (!GBE_BuildDotaPracticeLobbyKickedPopupPayload(response_7102)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7102 popup after practice lobby kick LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
        return true;
    }

    push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
    push_incoming_now(GBE_kDotaPopup | GBE_kProtoMask, response_7102, 0.01);
    ResetGCMemory("7081_kicked_from_lobby", false, false);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Detected local user kicked from generic Dota lobby. queued 25 and 7102 LobbyID=%llu generic_lobby_id=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
        reason ? reason : "generic_lobby_members_changed"
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_AdoptDotaGenericLobbyOwnerIfNeeded(const char *reason)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return false;

    CSteamID generic_owner = steam_client->steam_matchmaking->GetLobbyOwner(generic_lobby_id);
    if (!generic_owner.IsValid() || generic_owner.ConvertToUint64() == 0 || generic_owner.ConvertToUint64() == GBE_local_lobby.owner_steam_id)
        return false;

    const uint64 previous_owner_steam_id = GBE_local_lobby.owner_steam_id;
    const uint64 new_owner_steam_id = generic_owner.ConvertToUint64();
    const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();

    if (!is_server &&
        local_steam_id != 0ull &&
        previous_owner_steam_id != 0ull &&
        previous_owner_steam_id != local_steam_id &&
        new_owner_steam_id == local_steam_id &&
        GBE_local_lobby.lan &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.match_id != 0ull &&
        !GBE_local_lobby.connect.empty()) {
        if (!GBE_local_lobby.owner_adoption_suppressed_logged) {
            GBE_local_lobby.owner_adoption_suppressed_logged = true;
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Ignored generic lobby owner adoption during launched LAN peer disconnect reason=%s dota_lobby_id=%llu generic_lobby_id=%llu dota_owner=%llu generic_owner=%llu local=%llu state=%u game_state=%u match_id=%llu connect=%s",
                reason ? reason : "unknown",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
                static_cast<unsigned long long>(previous_owner_steam_id),
                static_cast<unsigned long long>(new_owner_steam_id),
                static_cast<unsigned long long>(local_steam_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                static_cast<unsigned long long>(GBE_local_lobby.match_id),
                GBE_local_lobby.connect.c_str()
            );
        }
        return false;
    }

    GBE_DotaLobbyMemberState new_owner{};
    new_owner.steam_id = new_owner_steam_id;
    new_owner.account_id = generic_owner.GetAccountID();
    new_owner.team = GBE_kDotaTeamGoodGuys;
    new_owner.slot = 0u;
    new_owner.connected = GBE_local_lobby.state == 3u;

    for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id != new_owner_steam_id)
            continue;
        new_owner = member;
        break;
    }

    GBE_local_lobby.owner_steam_id = new_owner_steam_id;
    GBE_local_lobby.owner_account_id = new_owner.account_id;
    GBE_local_lobby.owner_team = new_owner.team;
    GBE_local_lobby.owner_slot = new_owner.slot;
    GBE_local_lobby.owner_hero_id = new_owner.hero_id;
    GBE_local_lobby.owner_connected = new_owner.connected;
    if (new_owner_steam_id == local_steam_id) {
        GBE_local_lobby.owner_name = std::string(settings->get_local_name());
    } else {
        const char *owner_name = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
        GBE_local_lobby.owner_name = std::string(owner_name ? owner_name : "Lobby Host");
    }

    GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, new_owner);

    if (new_owner_steam_id == local_steam_id) {
        GBE_PublishDotaPracticeLobbyLocalMemberData(reason ? reason : "adopt_generic_owner");
        GBE_PublishDotaPracticeLobbyMetadata(reason ? reason : "adopt_generic_owner");
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Adopted generic lobby owner reason=%s dota_lobby_id=%llu generic_lobby_id=%llu old_owner=%llu new_owner=%llu local_is_owner=%u owner_name=%s team=%u slot=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(previous_owner_steam_id),
        static_cast<unsigned long long>(new_owner_steam_id),
        new_owner_steam_id == local_steam_id ? 1u : 0u,
        GBE_local_lobby.owner_name.c_str(),
        GBE_local_lobby.owner_team,
        GBE_local_lobby.owner_slot
    );
    return true;
}

void Steam_Game_Coordinator::GBE_PublishDotaPracticeLobbyLocalMemberData(const char *reason)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0)
        return;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return;

    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return;

    const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();
    const GBE_DotaLobbyMemberState *local_member = nullptr;
    for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id == local_steam_id) {
            local_member = &member;
            break;
        }
    }
    if (!local_member)
        return;

    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberTeamKey, std::to_string(local_member->team).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberSlotKey, std::to_string(local_member->slot).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberHeroKey, std::to_string(local_member->hero_id).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberConnectedKey, local_member->connected ? "1" : "0");
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberNameKey, std::string(settings->get_local_name()).c_str());

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Published generic lobby member data reason=%s dota_lobby_id=%llu generic_lobby_id=%llu steam_id=%llu team=%u slot=%u hero=%u connected=%u name=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(local_member->steam_id),
        local_member->team,
        local_member->slot,
        local_member->hero_id,
        local_member->connected ? 1u : 0u,
        settings->get_local_name()
    );
}

void Steam_Game_Coordinator::GBE_PublishDotaPracticeLobbyMetadata(const char *reason)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0)
        return;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return;

    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return;

    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMarkerKey, GBE_kDotaGenericLobbyMarkerValue);
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyDotaLobbyIdKey, std::to_string(GBE_local_lobby.lobby_id).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey, (GBE_local_lobby.room_name.empty() ? std::string("Lobby") : GBE_local_lobby.room_name).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameModeKey, std::to_string(GBE_local_lobby.game_mode).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerRegionKey, std::to_string(GBE_local_lobby.server_region).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyLanPingKey, GBE_local_lobby.lan_host_ping_location.c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyPassKeyKey, GBE_local_lobby.pass_key.c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey, GBE_local_lobby.allow_cheats ? "1" : "0");
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey, GBE_local_lobby.fill_with_bots ? "1" : "0");
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey, GBE_local_lobby.allow_spectating ? "1" : "0");
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey, std::to_string(GBE_local_lobby.visibility).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey, std::to_string(GBE_local_lobby.bot_difficulty_radiant).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey, std::to_string(GBE_local_lobby.bot_difficulty_dire).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey, std::to_string(GBE_local_lobby.bot_radiant).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey, std::to_string(GBE_local_lobby.bot_dire).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey, std::to_string(GBE_local_lobby.owner_steam_id).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey, std::to_string(GBE_local_lobby.owner_account_id).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey, (GBE_local_lobby.owner_name.empty() ? std::string(settings->get_local_name()) : GBE_local_lobby.owner_name).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey, std::to_string(GBE_local_lobby.state).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey, std::to_string(GBE_local_lobby.game_state).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey, std::to_string(GBE_local_lobby.match_id).c_str());
    const std::string normalized_connect = GBE_NormalizeDotaPracticeLobbyConnect(GBE_local_lobby.connect);
    GBE_local_lobby.connect = normalized_connect;
    if (GBE_local_lobby.match_id == 0) {
        GBE_local_lobby.server_id = 0ull;
    }
    if (GBE_shared_dota_lobby_state.valid && GBE_shared_dota_lobby_state.lobby_id == GBE_local_lobby.lobby_id) {
        GBE_shared_dota_lobby_state.connect = normalized_connect;
        if (GBE_local_lobby.match_id == 0) {
            GBE_shared_dota_lobby_state.server_id = 0ull;
        }
    }

    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey, std::to_string(GBE_local_lobby.server_id).c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey, normalized_connect.c_str());
    steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey, std::to_string(GBE_local_lobby.game_start_time).c_str());
    if (GBE_local_lobby.tv_secret_code != 0)
        steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvSecretCodeKey, std::to_string(GBE_local_lobby.tv_secret_code).c_str());
    if (GBE_local_lobby.tv_port != 0)
        steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvPortKey, std::to_string(GBE_local_lobby.tv_port).c_str());

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Published generic lobby metadata reason=%s dota_lobby_id=%llu generic_lobby_id=%llu room=%s mode=%u region=%u pass_len=%zu cheats=%u bots=%u spectating=%u visibility=%u bot_diff_r=%u bot_diff_d=%u state=%u game_state=%u match_id=%llu server_id=%llu connect=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        GBE_local_lobby.room_name.c_str(),
        GBE_local_lobby.game_mode,
        GBE_local_lobby.server_region,
        GBE_local_lobby.pass_key.size(),
        GBE_local_lobby.allow_cheats ? 1u : 0u,
        GBE_local_lobby.fill_with_bots ? 1u : 0u,
        GBE_local_lobby.allow_spectating ? 1u : 0u,
        GBE_local_lobby.visibility,
        GBE_local_lobby.bot_difficulty_radiant,
        GBE_local_lobby.bot_difficulty_dire,
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        normalized_connect.c_str()
    );
}

std::vector<Steam_Game_Coordinator::GBE_LocalLobby> Steam_Game_Coordinator::GBE_GetDotaGenericLobbySnapshots(const char *reason)
{
    std::vector<GBE_LocalLobby> snapshots;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return snapshots;

    steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();

    const std::vector<CSteamID> generic_lobbies = steam_client->steam_matchmaking->GetLobbyListSnapshot();
    for (const CSteamID &generic_lobby_id : generic_lobbies) {
        if (!generic_lobby_id.IsLobby())
            continue;

        const char *marker = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMarkerKey);
        if (std::string(marker ? marker : "") != GBE_kDotaGenericLobbyMarkerValue)
            continue;

        const uint64 dota_lobby_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyDotaLobbyIdKey));
        if (dota_lobby_id == 0)
            continue;

        const bool repaired_owner = steam_client->steam_matchmaking->RepairLobbyOwnerIfMissing(generic_lobby_id, reason ? reason : "generic_lobby_snapshot");
        if (repaired_owner) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Repaired missing generic lobby owner while reading snapshot reason=%s dota_lobby_id=%llu generic_lobby_id=%llu",
                reason ? reason : "generic_lobby_snapshot",
                static_cast<unsigned long long>(dota_lobby_id),
                static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64())
            );
        }

        CSteamID generic_owner_id = steam_client->steam_matchmaking->GetLobbyOwner(generic_lobby_id);

        GBE_LocalLobby snapshot{};
        snapshot.active = true;
        snapshot.lobby_id = dota_lobby_id;
        snapshot.generic_lobby_id = generic_lobby_id.ConvertToUint64();
        snapshot.owner_steam_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey));
        if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() != 0ull)
            snapshot.owner_steam_id = generic_owner_id.ConvertToUint64();
        snapshot.owner_account_id = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey));
        if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() == snapshot.owner_steam_id)
            snapshot.owner_account_id = generic_owner_id.GetAccountID();
        snapshot.owner_name = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
        if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() == settings->get_local_steam_id().ConvertToUint64()) {
            snapshot.owner_name = std::string(settings->get_local_name());
            steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey, std::to_string(snapshot.owner_steam_id).c_str());
            steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey, std::to_string(snapshot.owner_account_id).c_str());
            steam_client->steam_matchmaking->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey, snapshot.owner_name.c_str());
        }
        snapshot.room_name = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey);
        snapshot.game_mode = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameModeKey));
        snapshot.server_region = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerRegionKey));
        snapshot.state = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey));
        snapshot.game_state = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey));
        snapshot.match_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey));
        const std::string generic_server_id_raw = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey);
        snapshot.server_id = GBE_ParseUint64OrZero(generic_server_id_raw.c_str());
        snapshot.connect = GBE_NormalizeDotaPracticeLobbyConnect(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey));
        snapshot.game_start_time = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey));
        if (snapshot.state == 0u)
            snapshot.state = 1u;
        snapshot.lan = true;
        snapshot.lan_host_ping_location = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyLanPingKey);
        snapshot.pass_key = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyPassKeyKey);
        snapshot.allow_cheats = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey)) != 0u;
        snapshot.fill_with_bots = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey)) != 0u;
        snapshot.allow_spectating = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey)) != 0u;
        snapshot.visibility = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey));
        snapshot.bot_difficulty_radiant = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey));
        snapshot.bot_difficulty_dire = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey));
        snapshot.bot_radiant = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey));
        snapshot.bot_dire = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey));
        snapshot.owner_team = GBE_kDotaTeamGoodGuys;
        snapshot.owner_slot = 1u;
        snapshot.owner_connected = false;
        const std::vector<CSteamID> generic_members = steam_client->steam_matchmaking->GetLobbyMemberListSnapshot(generic_lobby_id);
        bool owner_in_generic_members = false;
        for (const CSteamID &member_id : generic_members) {
            if (!member_id.IsValid())
                continue;
            if (member_id.ConvertToUint64() == snapshot.owner_steam_id)
                owner_in_generic_members = true;

            GBE_DotaLobbyMemberState member{};
            member.steam_id = member_id.ConvertToUint64();
            member.account_id = member_id.GetAccountID();
            member.connected = false;
            if (snapshot.owner_steam_id != 0ull && member.steam_id == snapshot.owner_steam_id) {
                member.account_id = snapshot.owner_account_id != 0u ? snapshot.owner_account_id : member.account_id;
                member.team = snapshot.owner_team;
                member.slot = snapshot.owner_slot;
                member.hero_id = snapshot.owner_hero_id;
                const char *owner_team_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                if (!std::string(owner_team_raw ? owner_team_raw : "").empty()) {
                    member.team = GBE_ParseUint32OrZero(owner_team_raw);
                    snapshot.owner_team = member.team;
                }
                const char *owner_slot_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey);
                if (!std::string(owner_slot_raw ? owner_slot_raw : "").empty()) {
                    member.slot = GBE_ParseUint32OrZero(owner_slot_raw);
                    snapshot.owner_slot = member.slot;
                }
                member.hero_id = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                member.connected = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
                snapshot.owner_hero_id = member.hero_id;
                snapshot.owner_connected = member.connected;
            } else {
                const char *member_team_raw = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                member.team = std::string(member_team_raw ? member_team_raw : "").empty() ? GBE_kDotaTeamPlayerPool : GBE_ParseUint32OrZero(member_team_raw);
                member.slot = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey));
                member.hero_id = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                member.connected = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
            }
            GBE_UpsertDotaLobbyMember(snapshot.members, member);
        }
        if (snapshot.owner_account_id == 0)
            snapshot.owner_account_id = settings->get_local_steam_id().GetAccountID();
        if (snapshot.owner_name.empty())
            snapshot.owner_name = "Lobby Host";
        if (snapshot.room_name.empty())
            snapshot.room_name = "Lobby";

        GBE_DotaLobbyMemberState owner{};
        owner.steam_id = snapshot.owner_steam_id;
        owner.account_id = snapshot.owner_account_id;
        owner.team = snapshot.owner_team;
        owner.slot = snapshot.owner_slot;
        owner.hero_id = snapshot.owner_hero_id;
        owner.connected = snapshot.owner_connected;
        if (owner_in_generic_members || generic_members.empty())
            GBE_UpsertDotaLobbyMember(snapshot.members, owner);

        // Read SourceTV credentials from generic lobby data
        snapshot.tv_secret_code = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvSecretCodeKey));
        snapshot.tv_port = GBE_ParseUint32OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvPortKey));

        snapshots.push_back(snapshot);
    }

    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Read generic lobby snapshots reason=%s count=%zu", reason ? reason : "unknown", snapshots.size());
    return snapshots;
}

bool Steam_Game_Coordinator::GBE_FindDotaGenericLobbyByDotaLobbyId(uint64 dota_lobby_id, CSteamID &generic_lobby_id, GBE_LocalLobby *lobby_snapshot, const char *reason)
{
    const std::vector<GBE_LocalLobby> snapshots = GBE_GetDotaGenericLobbySnapshots(reason ? reason : "find_generic_by_dota_lobby_id");
    for (const GBE_LocalLobby &snapshot : snapshots) {
        if (snapshot.lobby_id != dota_lobby_id)
            continue;
        generic_lobby_id = CSteamID((uint64)snapshot.generic_lobby_id);
        if (lobby_snapshot)
            *lobby_snapshot = snapshot;
        return generic_lobby_id.IsLobby();
    }
    return false;
}

void Steam_Game_Coordinator::ResetGCMemory(const char *reason, bool leave_generic_lobby, bool clear_queued_messages)
{
    const uint64 previous_lobby_id = GBE_local_lobby.lobby_id;
    const uint64 previous_match_id = GBE_local_lobby.match_id;
    const uint64 previous_generic_lobby_id = GBE_local_lobby.generic_lobby_id;
    const size_t previous_pending_count = pending_messages.size();
    const size_t previous_incoming_count = incoming_messages.size();

    GBE_ResetDotaPracticeLobbyLaunchPeripheralState();
    GBE_ClearDotaPracticeLobbyLaunchRichPresence();

    if (leave_generic_lobby && GBE_local_lobby.generic_lobby_id != 0)
        GBE_LeaveGenericLobby();

    if (clear_queued_messages) {
        pending_messages.clear();
        std::queue<GC_Message> empty_messages;
        incoming_messages.swap(empty_messages);
        pending_message_sequence = 0;
    }

    GBE_local_lobby = GBE_LocalLobby{};
    GBE_shared_dota_lobby_state = GBE_SharedDotaLobbyState{};
    GBE_dota_private_lobby_snapshot_replayed = false;
    GBE_last_dota_launch_state_pushed_game_state = 0;
    GBE_pending_reset_after_cache_unsubscribed = false;
    GBE_pending_reset_after_cache_unsubscribed_lobby_id = 0;
    GBE_pending_dota_normal_signout_finalize_after_25 = false;
    GBE_pending_dota_normal_signout_finalize_lobby_id = 0;
    if (previous_lobby_id != 0 && GBE_suppressed_dota_abandon_lobby_id != previous_lobby_id)
        GBE_ClearDotaAbandonedLobbySuppression(previous_lobby_id, reason ? reason : "reset_gc_memory");
    GBE_pending_dota_abandon_finalize_after_7014 = false;
    GBE_pending_dota_abandon_finalize_lobby_id = 0;
    GBE_SyncSettingsLobbyFromGenericLobby(reason ? reason : "reset_gc_memory");
    GBE_UpdateDotaPracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] ResetGCMemory reason=%s leave_generic=%d clear_queues=%d previous_lobby_id=%llu previous_match_id=%llu previous_generic_lobby_id=%llu pending_count=%zu incoming_count=%zu",
        reason ? reason : "unknown",
        leave_generic_lobby ? 1 : 0,
        clear_queued_messages ? 1 : 0,
        static_cast<unsigned long long>(previous_lobby_id),
        static_cast<unsigned long long>(previous_match_id),
        static_cast<unsigned long long>(previous_generic_lobby_id),
        previous_pending_count,
        previous_incoming_count
    );
}

void Steam_Game_Coordinator::GBE_SyncSettingsLobbyFromGenericLobby(const char *reason)
{
    if (!settings)
        return;

    CSteamID target_lobby_id = k_steamIDNil;
    if (GBE_local_lobby.active && GBE_local_lobby.generic_lobby_id != 0) {
        CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
        if (generic_lobby_id.IsLobby())
            target_lobby_id = generic_lobby_id;
    }

    const CSteamID previous_lobby_id = settings->get_lobby();
    if (previous_lobby_id == target_lobby_id)
        return;

    settings->set_lobby(target_lobby_id);
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "synced settings lobby from generic reason=%s active=%u dota_lobby_id=%llu generic_lobby_id=%llu old_settings_lobby=%llu new_settings_lobby=%llu",
        reason ? reason : "unknown",
        GBE_local_lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(previous_lobby_id.ConvertToUint64()),
        static_cast<unsigned long long>(target_lobby_id.ConvertToUint64())
    );
}

void Steam_Game_Coordinator::GBE_RestoreSharedDotaLobbyState(const char *reason)
{
    if (!GBE_shared_dota_lobby_state.valid) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "restore skipped this=%p shared_lobby=%p reason=%s valid=0",
            static_cast<void *>(this),
            static_cast<void *>(&GBE_shared_dota_lobby_state),
            reason ? reason : "unknown"
        );
        return;
    }

    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_shared_dota_lobby_state.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "restore skipped for suppressed abandoned lobby this=%p shared_lobby=%p reason=%s lobby_id=%llu active=%u state=%u game_state=%u",
            static_cast<void *>(this),
            static_cast<void *>(&GBE_shared_dota_lobby_state),
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_shared_dota_lobby_state.lobby_id),
            GBE_shared_dota_lobby_state.active ? 1u : 0u,
            GBE_shared_dota_lobby_state.state,
            GBE_shared_dota_lobby_state.game_state
        );
        return;
    }

    if (!is_server) {
        if (!GBE_shared_dota_lobby_state.active)
            return;
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && GBE_local_lobby.lobby_id != GBE_shared_dota_lobby_state.lobby_id)
            return;

        if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
            // Only adopt if this GC instance belongs to a lobby member (or owner).
            // Bot/fake-player GC instances have steam_ids that are not lobby members
            // and should not adopt the shared lobby state (avoids hundreds of redundant
            // adopt cycles during post-game GC re-initialization).
            const uint64 local_sid = settings ? settings->get_local_steam_id().ConvertToUint64() : 0;
            if (local_sid != 0 && local_sid != GBE_shared_dota_lobby_state.owner_steam_id) {
                bool is_member = false;
                for (const auto &m : GBE_shared_dota_lobby_state.members) {
                    if (m.steam_id == local_sid) { is_member = true; break; }
                }
                if (!is_member) {
                    return;  // Not a lobby participant; skip adopt
                }
            }

            GBE_local_lobby.active = GBE_shared_dota_lobby_state.active;
            GBE_local_lobby.lobby_id = GBE_shared_dota_lobby_state.lobby_id;
            GBE_local_lobby.generic_lobby_id = GBE_shared_dota_lobby_state.generic_lobby_id;
            GBE_local_lobby.has_chat_channel = GBE_shared_dota_lobby_state.has_chat_channel;
            GBE_local_lobby.chat_channel_id = GBE_shared_dota_lobby_state.chat_channel_id;
            GBE_local_lobby.chat_channel_name = GBE_shared_dota_lobby_state.chat_channel_name;
            GBE_local_lobby.chat_channel_type = GBE_shared_dota_lobby_state.chat_channel_type;
            GBE_local_lobby.room_name = GBE_shared_dota_lobby_state.room_name;
            GBE_local_lobby.game_mode = GBE_shared_dota_lobby_state.game_mode;
            GBE_local_lobby.server_region = GBE_shared_dota_lobby_state.server_region;
            GBE_local_lobby.lan = GBE_shared_dota_lobby_state.lan;
            GBE_local_lobby.lan_host_ping_location = GBE_shared_dota_lobby_state.lan_host_ping_location;
            GBE_local_lobby.allow_cheats = GBE_shared_dota_lobby_state.allow_cheats;
            GBE_local_lobby.fill_with_bots = GBE_shared_dota_lobby_state.fill_with_bots;
            GBE_local_lobby.allow_spectating = GBE_shared_dota_lobby_state.allow_spectating;
            GBE_local_lobby.visibility = GBE_shared_dota_lobby_state.visibility;
            GBE_local_lobby.bot_difficulty_radiant = GBE_shared_dota_lobby_state.bot_difficulty_radiant;
            GBE_local_lobby.bot_difficulty_dire = GBE_shared_dota_lobby_state.bot_difficulty_dire;
            GBE_local_lobby.bot_radiant = GBE_shared_dota_lobby_state.bot_radiant;
            GBE_local_lobby.bot_dire = GBE_shared_dota_lobby_state.bot_dire;
            GBE_local_lobby.state = GBE_shared_dota_lobby_state.state;
            GBE_local_lobby.game_state = GBE_shared_dota_lobby_state.game_state;
            GBE_local_lobby.match_id = GBE_shared_dota_lobby_state.match_id;
            GBE_local_lobby.server_id = GBE_shared_dota_lobby_state.match_id != 0ull ? GBE_shared_dota_lobby_state.server_id : 0ull;
            GBE_local_lobby.owner_steam_id = GBE_shared_dota_lobby_state.owner_steam_id;
            GBE_local_lobby.owner_account_id = GBE_shared_dota_lobby_state.owner_account_id;
            GBE_local_lobby.owner_name = GBE_shared_dota_lobby_state.owner_name;
            GBE_local_lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(GBE_shared_dota_lobby_state.connect);
            GBE_local_lobby.game_start_time = GBE_shared_dota_lobby_state.game_start_time;
            GBE_local_lobby.owner_team = GBE_shared_dota_lobby_state.owner_team;
            GBE_local_lobby.owner_slot = GBE_shared_dota_lobby_state.owner_slot;
            GBE_local_lobby.owner_hero_id = GBE_shared_dota_lobby_state.owner_hero_id;
            GBE_local_lobby.owner_connected = GBE_shared_dota_lobby_state.owner_connected;
            GBE_local_lobby.members = GBE_shared_dota_lobby_state.members;
            GBE_local_lobby.launch_phase = GBE_shared_dota_lobby_state.launch_phase;
            GBE_local_lobby.launch_4511_seen = GBE_shared_dota_lobby_state.launch_4511_seen;
            GBE_local_lobby.has_broadcast_channel = GBE_shared_dota_lobby_state.has_broadcast_channel;
            GBE_local_lobby.broadcast_channel_id = GBE_shared_dota_lobby_state.broadcast_channel_id;
            GBE_local_lobby.broadcast_country_code = GBE_shared_dota_lobby_state.broadcast_country_code;
            GBE_local_lobby.broadcast_description = GBE_shared_dota_lobby_state.broadcast_description;
            GBE_local_lobby.broadcast_language_code = GBE_shared_dota_lobby_state.broadcast_language_code;
            GBE_local_lobby.pass_key = GBE_shared_dota_lobby_state.pass_key;
            GBE_local_lobby.has_cache_version = GBE_shared_dota_lobby_state.has_cache_version;
            GBE_local_lobby.cache_version = GBE_shared_dota_lobby_state.cache_version;
            GBE_local_lobby.has_cache_service_id = GBE_shared_dota_lobby_state.has_cache_service_id;
            GBE_local_lobby.cache_service_id = GBE_shared_dota_lobby_state.cache_service_id;
            GBE_local_lobby.cache_service_list = GBE_shared_dota_lobby_state.cache_service_list;
            GBE_local_lobby.has_cache_sync_version = GBE_shared_dota_lobby_state.has_cache_sync_version;
            GBE_local_lobby.cache_sync_version = GBE_shared_dota_lobby_state.cache_sync_version;

            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted full shared lobby on client this=%p shared_lobby=%p reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu",
                static_cast<void *>(this),
                static_cast<void *>(&GBE_shared_dota_lobby_state),
                reason ? reason : "unknown",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                static_cast<unsigned long long>(GBE_local_lobby.server_id)
            );
            GBE_SyncSettingsLobbyFromGenericLobby(reason ? reason : "restore_client_full_adopt");
            GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "restore_client_full_adopt");
            GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot(reason ? reason : "restore_client_full_adopt");
            GBE_PushDotaLoginSyncMessages();
            return;
        }

        bool changed = false;
        if (GBE_local_lobby.generic_lobby_id != GBE_shared_dota_lobby_state.generic_lobby_id) {
            GBE_local_lobby.generic_lobby_id = GBE_shared_dota_lobby_state.generic_lobby_id;
            changed = true;
        }
        const uint64 previous_server_id = GBE_local_lobby.server_id;
        const std::string previous_connect = GBE_local_lobby.connect;

        if (GBE_local_lobby.server_id != 0ull && GBE_shared_dota_lobby_state.match_id == 0ull) {
            GBE_local_lobby.server_id = 0ull;
            changed = true;
        }

        const std::string shared_connect = GBE_NormalizeDotaPracticeLobbyConnect(GBE_shared_dota_lobby_state.connect);
        if (!shared_connect.empty() && GBE_local_lobby.connect != shared_connect) {
            GBE_local_lobby.connect = shared_connect;
            changed = true;
        }

        if (GBE_shared_dota_lobby_state.match_id != 0 && GBE_local_lobby.match_id != GBE_shared_dota_lobby_state.match_id) {
            GBE_local_lobby.match_id = GBE_shared_dota_lobby_state.match_id;
            changed = true;
        }

        if (GBE_local_lobby.state != GBE_shared_dota_lobby_state.state) {
            GBE_local_lobby.state = GBE_shared_dota_lobby_state.state;
            changed = true;
        }

        if (GBE_local_lobby.game_state != GBE_shared_dota_lobby_state.game_state) {
            GBE_local_lobby.game_state = GBE_shared_dota_lobby_state.game_state;
            changed = true;
        }

        if (GBE_shared_dota_lobby_state.game_start_time != 0 && GBE_local_lobby.game_start_time != GBE_shared_dota_lobby_state.game_start_time) {
            GBE_local_lobby.game_start_time = GBE_shared_dota_lobby_state.game_start_time;
            changed = true;
        }

        if (GBE_local_lobby.room_name != GBE_shared_dota_lobby_state.room_name) {
            GBE_local_lobby.room_name = GBE_shared_dota_lobby_state.room_name;
            changed = true;
        }

        if (GBE_local_lobby.game_mode != GBE_shared_dota_lobby_state.game_mode) {
            GBE_local_lobby.game_mode = GBE_shared_dota_lobby_state.game_mode;
            changed = true;
        }

        if (GBE_local_lobby.server_region != GBE_shared_dota_lobby_state.server_region) {
            GBE_local_lobby.server_region = GBE_shared_dota_lobby_state.server_region;
            changed = true;
        }

        if (GBE_local_lobby.lan != GBE_shared_dota_lobby_state.lan) {
            GBE_local_lobby.lan = GBE_shared_dota_lobby_state.lan;
            changed = true;
        }

        if (GBE_local_lobby.lan_host_ping_location != GBE_shared_dota_lobby_state.lan_host_ping_location) {
            GBE_local_lobby.lan_host_ping_location = GBE_shared_dota_lobby_state.lan_host_ping_location;
            changed = true;
        }

        if (GBE_local_lobby.allow_cheats != GBE_shared_dota_lobby_state.allow_cheats) {
            GBE_local_lobby.allow_cheats = GBE_shared_dota_lobby_state.allow_cheats;
            changed = true;
        }

        if (GBE_local_lobby.fill_with_bots != GBE_shared_dota_lobby_state.fill_with_bots) {
            GBE_local_lobby.fill_with_bots = GBE_shared_dota_lobby_state.fill_with_bots;
            changed = true;
        }

        if (GBE_local_lobby.allow_spectating != GBE_shared_dota_lobby_state.allow_spectating) {
            GBE_local_lobby.allow_spectating = GBE_shared_dota_lobby_state.allow_spectating;
            changed = true;
        }

        if (GBE_local_lobby.pass_key != GBE_shared_dota_lobby_state.pass_key) {
            GBE_local_lobby.pass_key = GBE_shared_dota_lobby_state.pass_key;
            changed = true;
        }

        if (GBE_local_lobby.visibility != GBE_shared_dota_lobby_state.visibility) {
            GBE_local_lobby.visibility = GBE_shared_dota_lobby_state.visibility;
            changed = true;
        }

        if (GBE_local_lobby.bot_difficulty_radiant != GBE_shared_dota_lobby_state.bot_difficulty_radiant) {
            GBE_local_lobby.bot_difficulty_radiant = GBE_shared_dota_lobby_state.bot_difficulty_radiant;
            changed = true;
        }

        if (GBE_local_lobby.bot_difficulty_dire != GBE_shared_dota_lobby_state.bot_difficulty_dire) {
            GBE_local_lobby.bot_difficulty_dire = GBE_shared_dota_lobby_state.bot_difficulty_dire;
            changed = true;
        }

        if (GBE_local_lobby.bot_radiant != GBE_shared_dota_lobby_state.bot_radiant) {
            GBE_local_lobby.bot_radiant = GBE_shared_dota_lobby_state.bot_radiant;
            changed = true;
        }

        if (GBE_local_lobby.bot_dire != GBE_shared_dota_lobby_state.bot_dire) {
            GBE_local_lobby.bot_dire = GBE_shared_dota_lobby_state.bot_dire;
            changed = true;
        }

        if (GBE_local_lobby.owner_connected != GBE_shared_dota_lobby_state.owner_connected) {
            GBE_local_lobby.owner_connected = GBE_shared_dota_lobby_state.owner_connected;
            changed = true;
        }

        if (GBE_local_lobby.launch_phase != GBE_shared_dota_lobby_state.launch_phase) {
            GBE_local_lobby.launch_phase = GBE_shared_dota_lobby_state.launch_phase;
            changed = true;
        }

        if (GBE_local_lobby.launch_4511_seen != GBE_shared_dota_lobby_state.launch_4511_seen) {
            GBE_local_lobby.launch_4511_seen = GBE_shared_dota_lobby_state.launch_4511_seen;
            changed = true;
        }

        if (GBE_local_lobby.owner_team != GBE_shared_dota_lobby_state.owner_team) {
            GBE_local_lobby.owner_team = GBE_shared_dota_lobby_state.owner_team;
            changed = true;
        }

        if (GBE_local_lobby.owner_slot != GBE_shared_dota_lobby_state.owner_slot) {
            GBE_local_lobby.owner_slot = GBE_shared_dota_lobby_state.owner_slot;
            changed = true;
        }

        if (GBE_shared_dota_lobby_state.owner_hero_id != 0 && GBE_local_lobby.owner_hero_id != GBE_shared_dota_lobby_state.owner_hero_id) {
            GBE_local_lobby.owner_hero_id = GBE_shared_dota_lobby_state.owner_hero_id;
            changed = true;
        }

        if (!GBE_DotaLobbyMembersEqual(GBE_local_lobby.members, GBE_shared_dota_lobby_state.members)) {
            GBE_local_lobby.members = GBE_shared_dota_lobby_state.members;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_version != GBE_shared_dota_lobby_state.has_cache_version ||
                GBE_local_lobby.cache_version != GBE_shared_dota_lobby_state.cache_version) {
            GBE_local_lobby.has_cache_version = GBE_shared_dota_lobby_state.has_cache_version;
            GBE_local_lobby.cache_version = GBE_shared_dota_lobby_state.cache_version;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_service_id != GBE_shared_dota_lobby_state.has_cache_service_id ||
                GBE_local_lobby.cache_service_id != GBE_shared_dota_lobby_state.cache_service_id) {
            GBE_local_lobby.has_cache_service_id = GBE_shared_dota_lobby_state.has_cache_service_id;
            GBE_local_lobby.cache_service_id = GBE_shared_dota_lobby_state.cache_service_id;
            changed = true;
        }

        if (GBE_local_lobby.cache_service_list != GBE_shared_dota_lobby_state.cache_service_list) {
            GBE_local_lobby.cache_service_list = GBE_shared_dota_lobby_state.cache_service_list;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_sync_version != GBE_shared_dota_lobby_state.has_cache_sync_version ||
                GBE_local_lobby.cache_sync_version != GBE_shared_dota_lobby_state.cache_sync_version) {
            GBE_local_lobby.has_cache_sync_version = GBE_shared_dota_lobby_state.has_cache_sync_version;
            GBE_local_lobby.cache_sync_version = GBE_shared_dota_lobby_state.cache_sync_version;
            changed = true;
        }

        if (changed) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted shared runtime on client this=%p shared_lobby=%p reason=%s lobby_id=%llu generic_lobby_id=%llu old_server_id=%llu new_server_id=%llu old_connect=%s new_connect=%s",
                static_cast<void *>(this),
                static_cast<void *>(&GBE_shared_dota_lobby_state),
                reason ? reason : "unknown",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
                static_cast<unsigned long long>(previous_server_id),
                static_cast<unsigned long long>(GBE_local_lobby.server_id),
                previous_connect.c_str(),
                GBE_local_lobby.connect.c_str()
            );
        }

        // NOTE: Signature clearing was previously done here for LAN reconnect,
        // but it caused every restore_client_runtime invocation (including
        // routine lobby state syncs while the player is still connected) to
        // re-fire GameServerChangeRequested_t, producing an automatic
        // reconnect loop.  Manual reconnect works through Dota's own rich
        // presence "connect" field (+connect <LAN IP>:<port>) which is kept
        // up-to-date by GBE_ReapplyDotaPracticeLobbyLaunchRichPresence below,
        // so GameServerChangeRequested_t does not need to fire again.

        GBE_SyncSettingsLobbyFromGenericLobby(reason ? reason : "restore_client_runtime");
        GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "restore_client_runtime");
        GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot(reason ? reason : "restore_client_runtime");
        GBE_PushDotaLoginSyncMessages();
        return;
    }

    GBE_local_lobby.active = GBE_shared_dota_lobby_state.active;
    GBE_local_lobby.lobby_id = GBE_shared_dota_lobby_state.lobby_id;
    GBE_local_lobby.generic_lobby_id = GBE_shared_dota_lobby_state.generic_lobby_id;
    GBE_local_lobby.has_chat_channel = GBE_shared_dota_lobby_state.has_chat_channel;
    GBE_local_lobby.chat_channel_id = GBE_shared_dota_lobby_state.chat_channel_id;
    GBE_local_lobby.chat_channel_name = GBE_shared_dota_lobby_state.chat_channel_name;
    GBE_local_lobby.chat_channel_type = GBE_shared_dota_lobby_state.chat_channel_type;
    GBE_local_lobby.room_name = GBE_shared_dota_lobby_state.room_name;
    GBE_local_lobby.game_mode = GBE_shared_dota_lobby_state.game_mode;
    GBE_local_lobby.server_region = GBE_shared_dota_lobby_state.server_region;
    GBE_local_lobby.lan = GBE_shared_dota_lobby_state.lan;
    GBE_local_lobby.lan_host_ping_location = GBE_shared_dota_lobby_state.lan_host_ping_location;
    GBE_local_lobby.allow_cheats = GBE_shared_dota_lobby_state.allow_cheats;
    GBE_local_lobby.fill_with_bots = GBE_shared_dota_lobby_state.fill_with_bots;
    GBE_local_lobby.allow_spectating = GBE_shared_dota_lobby_state.allow_spectating;
    GBE_local_lobby.visibility = GBE_shared_dota_lobby_state.visibility;
    GBE_local_lobby.bot_difficulty_radiant = GBE_shared_dota_lobby_state.bot_difficulty_radiant;
    GBE_local_lobby.bot_difficulty_dire = GBE_shared_dota_lobby_state.bot_difficulty_dire;
    GBE_local_lobby.bot_radiant = GBE_shared_dota_lobby_state.bot_radiant;
    GBE_local_lobby.bot_dire = GBE_shared_dota_lobby_state.bot_dire;
    GBE_local_lobby.state = GBE_shared_dota_lobby_state.state;
    GBE_local_lobby.game_state = GBE_shared_dota_lobby_state.game_state;
    GBE_local_lobby.match_id = GBE_shared_dota_lobby_state.match_id;
    GBE_local_lobby.server_id = GBE_shared_dota_lobby_state.match_id != 0ull ? GBE_shared_dota_lobby_state.server_id : 0ull;
    GBE_local_lobby.owner_steam_id = GBE_shared_dota_lobby_state.owner_steam_id;
    GBE_local_lobby.owner_account_id = GBE_shared_dota_lobby_state.owner_account_id;
    GBE_local_lobby.owner_name = GBE_shared_dota_lobby_state.owner_name;
    GBE_local_lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(GBE_shared_dota_lobby_state.connect);
    GBE_local_lobby.game_start_time = GBE_shared_dota_lobby_state.game_start_time;
    GBE_local_lobby.owner_team = GBE_shared_dota_lobby_state.owner_team;
    GBE_local_lobby.owner_slot = GBE_shared_dota_lobby_state.owner_slot;
    GBE_local_lobby.owner_hero_id = GBE_shared_dota_lobby_state.owner_hero_id;
    GBE_local_lobby.owner_connected = GBE_shared_dota_lobby_state.owner_connected;
    GBE_local_lobby.members = GBE_shared_dota_lobby_state.members;
    GBE_local_lobby.launch_phase = GBE_shared_dota_lobby_state.launch_phase;
    GBE_local_lobby.has_broadcast_channel = GBE_shared_dota_lobby_state.has_broadcast_channel;
    GBE_local_lobby.broadcast_channel_id = GBE_shared_dota_lobby_state.broadcast_channel_id;
    GBE_local_lobby.broadcast_country_code = GBE_shared_dota_lobby_state.broadcast_country_code;
    GBE_local_lobby.broadcast_description = GBE_shared_dota_lobby_state.broadcast_description;
    GBE_local_lobby.broadcast_language_code = GBE_shared_dota_lobby_state.broadcast_language_code;
    GBE_local_lobby.pass_key = GBE_shared_dota_lobby_state.pass_key;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "restored shared lobby this=%p shared_lobby=%p reason=%s active=%u lobby_id=%llu generic_lobby_id=%llu match_id=%llu owner_steam_id=%llu owner_account_id=%u state=%u game_state=%u team=%u slot=%u connect=%s",
        static_cast<void *>(this),
        static_cast<void *>(&GBE_shared_dota_lobby_state),
        reason ? reason : "unknown",
        GBE_local_lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(GBE_local_lobby.owner_steam_id),
        GBE_local_lobby.owner_account_id,
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        GBE_local_lobby.owner_team,
        GBE_local_lobby.owner_slot,
        GBE_local_lobby.connect.c_str()
    );
    GBE_SyncSettingsLobbyFromGenericLobby(reason ? reason : "restore_server_or_full");
    GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "restore_server_or_full");
}

void Steam_Game_Coordinator::GBE_MaybeReplayCurrentDotaPrivateLobbySnapshot(const char *reason)
{
    if (is_server) {
        GBE_dota_private_lobby_snapshot_replayed = false;
        return;
    }

    GBE_LocalLobby lobby{};
    if (!GBE_CaptureCurrentDotaLobbyState(reason ? reason : "replay_current_private_lobby_snapshot", lobby, false)) {
        GBE_dota_private_lobby_snapshot_replayed = false;
        return;
    }

    if (GBE_ShouldSuppressDotaAbandonedLobby(lobby.lobby_id)) {
        GBE_dota_private_lobby_snapshot_replayed = false;
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped replaying current private lobby snapshot for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state
        );
        return;
    }

    const bool ready_for_private_lobby_snapshot =
        lobby.state == 2u &&
        lobby.game_state >= 2u;

    if (!ready_for_private_lobby_snapshot) {
        GBE_dota_private_lobby_snapshot_replayed = false;
        return;
    }

    if (GBE_dota_private_lobby_snapshot_replayed)
        return;

    const bool lan_launch_active =
        lobby.lan &&
        lobby.match_id != 0ull;

    std::string response_24;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(lobby, GBE_GetDotaLobbyOwnerName(), response_24, is_server || lan_launch_active)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building current private lobby snapshot 24 reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    std::string response_26;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(lobby, GBE_GetDotaLobbyOwnerName(), response_26, is_server || lan_launch_active)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building current private lobby snapshot 26 reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    GBE_RecordDotaLobbyCacheSubscriptionState(response_24, reason ? reason : "replay_current_private_lobby_snapshot");
    push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
    push_incoming_now(
        GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
        response_26,
        true,
        lobby.state,
        lobby.game_state
    );
    GBE_dota_private_lobby_snapshot_replayed = true;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "replayed current private lobby snapshot reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu size24=%zu size26=%zu",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(lobby.lobby_id),
        lobby.state,
        lobby.game_state,
        static_cast<unsigned long long>(lobby.server_id),
        response_24.size(),
        response_26.size()
    );
}

void Steam_Game_Coordinator::GBE_PushDotaLaunchStateToClientPeer(const char *reason)
{
    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped pushing launch state from suppressed abandoned lobby reason=%s source=%p is_server=%u lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(this),
            is_server ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        return;
    }

    Steam_Game_Coordinator *target = this;
    if (is_server) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_game_coordinator)
            target = steam_client->steam_game_coordinator;
    }

    if (!target || target->is_server || target->gc_profile != GC_PROFILE_DOTA2)
        return;

    target->GBE_RestoreSharedDotaLobbyState(reason ? reason : "push_launch_state_to_client");

    if (target->GBE_ShouldSuppressDotaAbandonedLobby(GBE_shared_dota_lobby_state.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped pushing launch state to client for suppressed abandoned lobby reason=%s target=%p lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(GBE_shared_dota_lobby_state.lobby_id)
        );
        return;
    }

    GBE_LocalLobby lobby{};
    if (!target->GBE_CaptureCurrentDotaLobbyState(reason ? reason : "push_launch_state_to_client", lobby, false)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped pushing launch state to client reason=%s target=%p active=0",
            reason ? reason : "unknown",
            static_cast<void *>(target)
        );
        return;
    }

    if (lobby.state != 2u || lobby.game_state < 1u || (lobby.server_id == 0 && lobby.connect.empty())) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped pushing launch state to client reason=%s target=%p lobby_id=%llu state=%u game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    if (target->GBE_last_dota_launch_state_pushed_game_state >= lobby.game_state) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate launch state push to client reason=%s target=%p lobby_id=%llu state=%u game_state=%u last_game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            target->GBE_last_dota_launch_state_pushed_game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    const uint64 target_local_steam_id = target->settings ? target->settings->get_local_steam_id().ConvertToUint64() : 0ull;
    const bool target_owner_lan_launch =
        target_local_steam_id != 0ull &&
        lobby.owner_steam_id != 0ull &&
        target_local_steam_id == lobby.owner_steam_id &&
        lobby.lan &&
        lobby.match_id != 0ull;

    std::string response_24;
    if (!target->GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(lobby, target->GBE_GetDotaLobbyOwnerName(), response_24, target_owner_lan_launch)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building launch state 24 for client reason=%s target=%p lobby_id=%llu state=%u game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    std::string response_26;
    if (!target->GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(lobby, target->GBE_GetDotaLobbyOwnerName(), response_26, target_owner_lan_launch)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building launch state 26 for client reason=%s target=%p lobby_id=%llu state=%u game_state=%u server_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id)
        );
        return;
    }

    target->GBE_RecordDotaLobbyCacheSubscriptionState(response_24, reason ? reason : "push_launch_state_to_client");
    target->push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
    target->push_incoming_now(
        GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
        response_26,
        true,
        lobby.state,
        lobby.game_state
    );
    target->GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(reason ? reason : "push_launch_state_to_client");
    target->GBE_last_dota_launch_state_pushed_game_state = lobby.game_state;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "pushed launch state to client reason=%s target=%p lobby_id=%llu state=%u game_state=%u server_id=%llu size24=%zu size26=%zu",
        reason ? reason : "unknown",
        static_cast<void *>(target),
        static_cast<unsigned long long>(lobby.lobby_id),
        lobby.state,
        lobby.game_state,
        static_cast<unsigned long long>(lobby.server_id),
        response_24.size(),
        response_26.size()
    );
}

bool Steam_Game_Coordinator::GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(const GBE_LocalLobby &lobby, const std::string &player_name, std::string &message, bool preserve_server_id)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GBE_GetDotaLobbyOwnerAccountId();
    const bool launch_started = lobby.match_id != 0;
    const std::string effective_player_name = player_name.empty() ? GBE_GetDotaLobbyOwnerName() : player_name;
    const std::string effective_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    uint64 effective_server_id = 0ull;
    if (preserve_server_id && launch_started) {
        effective_server_id = lobby.server_id;
        if (effective_server_id == 0ull) {
            if (is_server && settings)
                effective_server_id = settings->get_local_steam_id().ConvertToUint64();
            if (effective_server_id == 0ull && !is_server && settings && owner_steam_id == settings->get_local_steam_id().ConvertToUint64()) {
                Steam_Client *steam_client = get_steam_client();
                if (steam_client && steam_client->settings_server)
                    effective_server_id = steam_client->settings_server->get_local_steam_id().ConvertToUint64();
            }
        }
    }
    GBE_LocalLobby effective_lobby = lobby;
    effective_lobby.server_id = effective_server_id;
    effective_lobby.connect = effective_connect;

    const bool launched_lan_with_remote_members = launch_started && lobby.lan && lobby.members.size() > 1;

    if ((!launch_started || launched_lan_with_remote_members) && lobby.members.size() > 1)
        return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedPayload(effective_lobby, effective_player_name, message);

    if (launch_started && owner_steam_id != 0 && owner_account_id != 0) {
        if (GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(
                owner_account_id,
                owner_steam_id,
                lobby.lobby_id,
                lobby.state,
                lobby.game_state,
                effective_server_id,
                lobby.match_id,
                lobby.game_start_time,
                effective_connect,
                effective_player_name,
                lobby.room_name,
                lobby.game_mode,
                lobby.server_region,
                lobby.lan,
                lobby.lan_host_ping_location,
                lobby.allow_cheats,
                lobby.fill_with_bots,
                lobby.allow_spectating,
                lobby.visibility,
                lobby.bot_difficulty_radiant,
                lobby.bot_difficulty_dire,
                lobby.bot_radiant,
                lobby.bot_dire,
                lobby.owner_team,
                lobby.owner_slot,
                lobby.owner_hero_id,
                lobby.pass_key,
                owner_account_id,
                message)) {
            return true;
        }
    }

    return GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplay(effective_lobby, effective_player_name, message);
}

bool Steam_Game_Coordinator::GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(const GBE_LocalLobby &lobby, const std::string &player_name, std::string &message, bool preserve_server_id)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GBE_GetDotaLobbyOwnerAccountId();
    const std::string effective_player_name = player_name.empty() ? GBE_GetDotaLobbyOwnerName() : player_name;
    const std::string effective_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    const uint32 startup_account_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(owner_account_id, lobby.state, lobby.game_state);
    uint64 effective_server_id = 0ull;
    if (preserve_server_id && lobby.match_id != 0) {
        effective_server_id = lobby.server_id;
        if (effective_server_id == 0ull) {
            if (is_server && settings)
                effective_server_id = settings->get_local_steam_id().ConvertToUint64();
            if (effective_server_id == 0ull && !is_server && settings && owner_steam_id == settings->get_local_steam_id().ConvertToUint64()) {
                Steam_Client *steam_client = get_steam_client();
                if (steam_client && steam_client->settings_server)
                    effective_server_id = steam_client->settings_server->get_local_steam_id().ConvertToUint64();
            }
        }
    }
    GBE_LocalLobby effective_lobby = lobby;
    effective_lobby.server_id = effective_server_id;
    effective_lobby.connect = effective_connect;

    const bool launched_lan_with_remote_members = lobby.match_id != 0 && lobby.lan && lobby.members.size() > 1;

    if ((lobby.match_id == 0 || launched_lan_with_remote_members) && lobby.members.size() > 1)
        return GBE_BuildCurrentDotaPracticeLobbyDetailsUpdate(effective_lobby, effective_player_name, message);

    if (owner_steam_id != 0 && owner_account_id != 0) {
        if (GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
                GBE_kDotaOfficial032PracticeLobby26Hex,
                "authoritative practice lobby 26",
                owner_account_id,
                owner_steam_id,
                lobby.lobby_id,
                effective_server_id,
                lobby.match_id,
                lobby.game_start_time,
                effective_connect,
                effective_player_name,
                lobby.room_name,
                lobby.game_mode,
                lobby.server_region,
                lobby.lan,
                lobby.lan_host_ping_location,
                lobby.allow_cheats,
                lobby.fill_with_bots,
                lobby.allow_spectating,
                lobby.visibility,
                lobby.bot_difficulty_radiant,
                lobby.bot_difficulty_dire,
                lobby.bot_radiant,
                lobby.bot_dire,
                lobby.owner_team,
                lobby.owner_slot,
                lobby.owner_hero_id,
                lobby.pass_key,
                lobby.state,
                lobby.game_state,
                startup_account_id != 0u,
                startup_account_id,
                message)) {
            return true;
        }
    }

    return GBE_BuildCurrentDotaPracticeLobbyDetailsUpdate(effective_lobby, effective_player_name, message);
}

uint64 Steam_Game_Coordinator::GBE_GetDotaLobbyOwnerSteamId() const
{
    if (GBE_local_lobby.owner_steam_id != 0)
        return GBE_local_lobby.owner_steam_id;

    if (GBE_shared_dota_lobby_state.owner_steam_id != 0)
        return GBE_shared_dota_lobby_state.owner_steam_id;

    return settings->get_local_steam_id().ConvertToUint64();
}

uint32 Steam_Game_Coordinator::GBE_GetDotaLobbyOwnerAccountId() const
{
    if (GBE_local_lobby.owner_account_id != 0)
        return GBE_local_lobby.owner_account_id;

    if (GBE_shared_dota_lobby_state.owner_account_id != 0)
        return GBE_shared_dota_lobby_state.owner_account_id;

    return settings->get_local_steam_id().GetAccountID();
}

std::string Steam_Game_Coordinator::GBE_GetDotaLobbyOwnerName() const
{
    if (!GBE_local_lobby.owner_name.empty())
        return GBE_local_lobby.owner_name;

    if (!GBE_shared_dota_lobby_state.owner_name.empty())
        return GBE_shared_dota_lobby_state.owner_name;

    return std::string(settings->get_local_name());
}

void Steam_Game_Coordinator::GBE_LeaveGenericLobby()
{
    GBE_ResetDotaPracticeLobbyLaunchPeripheralState();
    if (GBE_local_lobby.generic_lobby_id == 0) {
        GBE_SyncSettingsLobbyFromGenericLobby("leave_generic_lobby_noop");
        return;
    }

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking) {
        CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
        if (generic_lobby_id.IsLobby())
            steam_client->steam_matchmaking->LeaveLobby(generic_lobby_id);
    }

    GBE_local_lobby.generic_lobby_id = 0;
    GBE_SyncSettingsLobbyFromGenericLobby("leave_generic_lobby");
}

bool Steam_Game_Coordinator::GBE_SyncGenericLobbyGameServer(const char *reason)
{
    if (!is_server)
        return false;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0 || GBE_local_lobby.server_id == 0)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking || !steam_client->steam_gameserver)
        return false;

    Steam_GameServer *game_server = steam_client->steam_gameserver;
    if (!game_server->BLoggedOn())
        return false;

    uint32 lobby_ip = game_server->GetPublicIP_old();
    if (GBE_local_lobby.lan) {
        const uint32 connect_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_local_lobby.connect);
        if (connect_ip != 0)
            lobby_ip = connect_ip;
        else if (network)
            lobby_ip = network->getOwnIP();
    }
    constexpr uint16 lobby_port = 27015u;
    CSteamID lobby_steam_id((uint64)GBE_local_lobby.generic_lobby_id);
    CSteamID gameserver_steam_id((uint64)GBE_local_lobby.server_id);
    const bool has_ip_server_id = GBE_local_lobby.server_id != 0ull && !gameserver_steam_id.IsValid() && GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_local_lobby.connect) != 0u;
    if (!lobby_steam_id.IsLobby() || (!gameserver_steam_id.IsValid() && !has_ip_server_id))
        return false;

    uint32 previous_ip = 0;
    uint16 previous_port = 0;
    CSteamID previous_server_id = k_steamIDNil;
    const bool had_previous_gameserver = steam_client->steam_matchmaking->GetLobbyGameServer(
        lobby_steam_id,
        &previous_ip,
        &previous_port,
        &previous_server_id);

    if (had_previous_gameserver &&
            previous_server_id == gameserver_steam_id &&
            previous_ip == lobby_ip &&
            previous_port == lobby_port) {
        return false;
    }

    steam_client->steam_matchmaking->SetLobbyGameServer(
        lobby_steam_id,
        lobby_ip,
        lobby_port,
        gameserver_steam_id);

    if (steam_client->steam_user) {
        steam_client->steam_user->AdvertiseGame(gameserver_steam_id, lobby_ip, lobby_port);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "synced generic lobby gameserver reason=%s dota_lobby_id=%llu generic_lobby_id=%llu server_id=%llu ip=%s port=%u had_previous=%u previous_server_id=%llu previous_ip=%s previous_port=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        GBE_FormatIPv4(lobby_ip).c_str(),
        static_cast<unsigned>(lobby_port),
        had_previous_gameserver ? 1u : 0u,
        static_cast<unsigned long long>(previous_server_id.ConvertToUint64()),
        GBE_FormatIPv4(previous_ip).c_str(),
        static_cast<unsigned>(previous_port)
    );

    return true;
}

bool Steam_Game_Coordinator::GBE_TrySyncDotaLobbyServerIdFromGameServer(const char *reason)
{
    if (!is_server)
        return false;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.match_id == 0)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_gameserver)
        return false;

    Steam_GameServer *game_server = steam_client->steam_gameserver;
    if (!game_server->BLoggedOn())
        return false;

    uint32 connect_server_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_local_lobby.connect);
    if (connect_server_ip == 0u && GBE_local_lobby.lan && network)
        connect_server_ip = network->getOwnIP();

    const uint64 derived_server_id = GBE_BuildDotaPracticeLobbyIpServerId(connect_server_ip);
    if (GBE_local_lobby.server_id == 0ull)
        return false;

    const uint64 previous_server_id = GBE_local_lobby.server_id;
    GBE_local_lobby.server_id = derived_server_id;
    if (GBE_shared_dota_lobby_state.valid && GBE_shared_dota_lobby_state.lobby_id == GBE_local_lobby.lobby_id)
        GBE_shared_dota_lobby_state.server_id = derived_server_id;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "synced lobby server_id from connect endpoint reason=%s lobby_id=%llu match_id=%llu old=%llu derived=%llu lan_ip=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(previous_server_id),
        static_cast<unsigned long long>(derived_server_id),
        GBE_FormatIPv4(connect_server_ip).c_str()
    );

    GBE_PublishSharedDotaLobbyState(reason ? reason : "server_id_clear");
    GBE_PushDotaLaunchStateToClientPeer(reason ? reason : "server_id_clear");
    return true;
}

static bool GBE_ShouldPreferDotaLobbyConnectUpdate(const std::string &current_connect, const std::string &candidate_connect)
{
    if (candidate_connect.empty() || current_connect == candidate_connect)
        return false;

    if (current_connect.empty())
        return true;

    const uint32 candidate_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(candidate_connect);
    if (candidate_ip == 0u)
        return false;

    if (current_connect == GBE_FormatDotaPracticeLobbyLoopbackConnect())
        return true;

    return false;
}

bool Steam_Game_Coordinator::GBE_HandleDotaDirectPostLoginRequest(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    GBE_RestoreSharedDotaLobbyState("direct_post_login_request");

    const uint32 request_emsg = GBE_GC_MaskedEMsg(unMsgType);

    ProtoBufMsgHeader_t hdr{};
    CMsgProtoBufHeader protohdr;
    const uint8 *body = nullptr;
    size_t body_size = 0;
    if (!GBE_ParseDirectProtoContext(pubData, cubData, hdr, protohdr, body, body_size)) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed parsing direct request req=%u len=%u", request_emsg, cubData);
        return false;
    }

    const bool has_source_job = protohdr.has_job_id_source();
    const uint64 source_job = has_source_job ? protohdr.job_id_source() : 0ull;

    {
        gbe::gc::GcDecodedPacket direct_pkt{};
        direct_pkt.valid = true;
        direct_pkt.inner_emsg = request_emsg;
        direct_pkt.has_source_job = has_source_job;
        direct_pkt.source_job_id = source_job;
        direct_pkt.body.assign(reinterpret_cast<const char *>(body), body_size);
        direct_pkt.delivery = gbe::gc::GcDeliveryContext::Direct(
            settings->get_local_game_id().AppID(),
            settings->get_local_steam_id().ConvertToUint64());

        if (GBE_DispatchUnifiedDotaGcRoute(direct_pkt))
            return true;
    }

    // Handle k_EMsgClientToGCUnlockItemStyle (2571) -> reply 2572
    // In LAN mode all styles are unlocked, so always reply with success.
    // Proto: CMsgClientToGCUnlockItemStyle { optional uint64 item_to_unlock = 1; optional uint32 style_index = 2 [default = 255]; repeated uint64 consumable_item_ids = 3; }
    // Proto: CMsgClientToGCUnlockItemStyleResponse { optional EUnlockStyle response = 1 [default = k_UnlockStyle_Succeeded]; optional uint64 item_id = 2; optional uint32 style_index = 3 [default = 255]; }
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

    const uint8 *template_bytes = nullptr;
    size_t template_size = 0;
    const char *template_hex = nullptr;
    uint32 response_emsg = 0;
    bool replace_account = false;
    bool replace_steam_id = false;
    const char *response_note = "";

    if (request_emsg == 8727) {
        std::string response_message;
        if (!GBE_BuildDota8728ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8728u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8728u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8727->8728 minimal success"
        );
        push_incoming_now(8728u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8886) {
        std::string response_message;
        if (!GBE_BuildDota8887ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8887u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8887u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8886->8887 minimal success"
        );
        push_incoming_now(8887u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7427) {
        std::string response_message;
        if (!GBE_BuildDota7428ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7428u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            7428u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "7427->7428 minimal notifications response"
        );
        push_incoming_now(7428u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8793) {
        std::string response_message;
        if (!GBE_BuildDota8794ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8794u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8794u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8793->8794 minimal success"
        );
        push_incoming_now(8794u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 4523) {
        std::string response_message;
        if (!GBE_BuildDota4524ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 4524u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            4524u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "4523->4524 minimal upload_rate_modifier=1.0"
        );
        push_incoming_now(4524u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7534) {
        uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);

        std::string response_message;
        if (!GBE_BuildDota7535ResponsePayload(static_cast<uint32>(account_id_field), has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7535u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7534->7535 minimal profile card account_id=%u",
            request_emsg,
            7535u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            static_cast<unsigned>(account_id_field)
        );
        push_incoming_now(7535u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 2581) {
        uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);

        std::string response_message;
        if (!GBE_BuildDota2582LookupAccountNameResponsePayload(
                static_cast<uint32>(account_id_field),
                std::string(settings->get_local_name()),
                has_source_job,
                source_job,
                response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 2582u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=2581->2582 lookup account name account_id=%u",
            request_emsg,
            2582u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            static_cast<unsigned>(account_id_field)
        );
        push_incoming_now(2582u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7503) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        const uint32 account_id = settings->get_local_steam_id().GetAccountID();
        std::string response_message;
        if (!GBE_BuildDota7504ResponsePayload(account_id, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7504u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7503->7504 parsed valid=%u fields=%u emoticon data account_id=%u",
            request_emsg,
            7504u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            account_id
        );
        push_incoming_now(7504u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8095) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        const uint32 account_id = settings->get_local_steam_id().GetAccountID();
        std::string response_message;
        if (!GBE_BuildDota8096ResponsePayload(account_id, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8096u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8095->8096 parsed valid=%u fields=%u conduct scorecard account_id=%u",
            request_emsg,
            8096u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            account_id
        );
        push_incoming_now(8096u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8800) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        std::string response_message;
        if (!GBE_BuildDota8801ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8801u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8800->8801 parsed valid=%u fields=%u coaching summary success",
            request_emsg,
            8801u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count
        );
        push_incoming_now(8801u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8879) {
        const GBE_DotaRankRequestShape request_shape = GBE_ParseDotaRankRequestShape(body, body_size);
        std::string response_message;
        if (!GBE_BuildDota8880ResponsePayload(request_shape, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8880u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8879->8880 parsed valid=%u fields=%u has_rank_type=%u rank_type=%u",
            request_emsg,
            8880u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            request_shape.has_rank_type ? 1u : 0u,
            request_shape.rank_type
        );
        push_incoming_now(8880u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7450) {
        std::vector<uint32> account_ids;
        if (!GBE_ExtractProtoPackedUint32Field(body, body_size, GBE_FindProtoField(body, body_size, 1), account_ids) || account_ids.empty())
            account_ids.push_back(settings->get_local_steam_id().GetAccountID());

        std::string response_message;
        if (!GBE_BuildDota7451BatchPlayerResourcesResponsePayload(account_ids, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7451u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7450->7451 minimal batch player resources accounts=%zu",
            request_emsg,
            7451u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            account_ids.size()
        );
        push_incoming_now(7451u | GBE_kProtoMask, response_message);

        // After 7451, send per-player item CacheSubscribed so the dedicated
        // server knows each player's equipped cosmetics (loadout).
        // In Valve's system the GC pushes a CMsgSOCacheSubscribed (owner type=1)
        // containing each player's CSOEconItem list.  GBE's server GC does not
        // have this data, so we read it from the client GC (same process) for the
        // local player, and from all_user_items for remote players (populated via
        // network inventory exchange).
        if (is_server && gc_profile == GC_PROFILE_DOTA2) {
            Steam_Client *steam_client = get_steam_client();
            Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;

            for (uint32 target_account_id : account_ids) {
                const uint64 player_steam64 = static_cast<uint64>(target_account_id) + 76561197960265728ull;
                const CSteamID player_steam_id(player_steam64);

                // Determine which item source to use for this player.
                // [FIX] On a listen server the server GC's
                // settings->get_local_steam_id() returns the game-server
                // steam ID (90071999...), NOT the lobby owner's personal
                // steam ID.  So we also check against the lobby owner's
                // steam ID to correctly identify the host player and read
                // their items from the client GC.
                std::vector<const Econ_Item *> equipped_items;

                const uint64 local_steam64 = settings->get_local_steam_id().ConvertToUint64();
                const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
                const bool is_host_player = (player_steam64 == local_steam64 || player_steam64 == owner_steam64);

                if (is_host_player && client_gc) {
                    // Host player: read from client GC (same process)
                    const auto &client_items = client_gc->get_items();
                    for (const auto &item : client_items) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                } else if (all_user_items.count(player_steam64)) {
                    // Remote player: read from all_user_items (received via network)
                    const auto &remote_items = all_user_items.at(player_steam64);
                    for (const auto &item : remote_items) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                }

                if (equipped_items.empty()) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "no equipped items for player at 7450 time: account_id=%u steam64=%llu is_local=%d is_host=%d has_remote_data=%d",
                        target_account_id,
                        static_cast<unsigned long long>(player_steam64),
                        (player_steam64 == local_steam64) ? 1 : 0,
                        is_host_player ? 1 : 0,
                        all_user_items.count(player_steam64) ? 1 : 0
                    );
                    continue;
                }

                // Build a CMsgSOCacheSubscribed with owner type=1 (player)
                // containing type_id=1 (CSOEconItem) objects.
                std::string owner_soid;
                GBE_AppendProtoVarIntField(owner_soid, 1u, 1u);
                GBE_AppendProtoVarIntField(owner_soid, 2u, player_steam64);

                std::string subscribed_type;
                GBE_AppendProtoVarIntField(subscribed_type, 1u, 1u);
                for (const Econ_Item *item_ptr : equipped_items) {
                    const std::string serialized = client_gc ?
                        client_gc->serialize_item_to_gcprotobuf(*item_ptr, player_steam_id) :
                        serialize_item_to_gcprotobuf(*item_ptr, player_steam_id);
                    GBE_AppendProtoBytesField(subscribed_type, 2u, serialized);
                }

                std::string cache_body;
                GBE_AppendProtoBytesField(cache_body, 2u, subscribed_type);
                GBE_AppendProtoFixed64Field(cache_body, 3u, 1ull);
                GBE_AppendProtoBytesField(cache_body, 4u, owner_soid);

                std::string cache_message;
                GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_body, cache_message);
                push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "pushed player item CacheSubscribed for server: account_id=%u steam64=%llu equipped_items=%zu message_size=%zu",
                    target_account_id,
                    static_cast<unsigned long long>(player_steam64),
                    equipped_items.size(),
                    cache_message.size()
                );
            }
        }

        return true;
    }

    if (request_emsg == 7034) {
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && GBE_local_lobby.match_id != 0 && (GBE_local_lobby.server_id != 0 || !GBE_local_lobby.connect.empty())) {
            const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
            bool queued_runtime_lobby_update = false;

            bool updated_owner_team_or_slot_from_7034 = false;
            if (request_shape.has_draft_steam_id && request_shape.draft_steam_id == GBE_GetDotaLobbyOwnerSteamId()) {
                if (request_shape.has_draft_team && GBE_local_lobby.owner_team != request_shape.draft_team) {
                    GBE_local_lobby.owner_team = request_shape.draft_team;
                    updated_owner_team_or_slot_from_7034 = true;
                }

                const uint32 draft_owner_slot = request_shape.has_draft_team_slot ? (request_shape.draft_team_slot + 1u) : 0u;
                if (draft_owner_slot != 0u && GBE_local_lobby.owner_slot != draft_owner_slot) {
                    GBE_local_lobby.owner_slot = draft_owner_slot;
                    updated_owner_team_or_slot_from_7034 = true;
                }
            }

            if (updated_owner_team_or_slot_from_7034) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "updated owner team/slot from 7034 draft team=%u slot=%u source_job=%llu state=%u game_state=%u",
                    GBE_local_lobby.owner_team,
                    GBE_local_lobby.owner_slot,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                GBE_PublishSharedDotaLobbyState("7034_draft_team_slot");
            }

            if (request_shape.has_connected_steam_id && request_shape.connected_steam_id == GBE_GetDotaLobbyOwnerSteamId() && request_shape.has_connected_hero_id && request_shape.connected_hero_id != 0u && GBE_local_lobby.owner_hero_id != request_shape.connected_hero_id) {
                GBE_local_lobby.owner_hero_id = request_shape.connected_hero_id;
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "updated owner hero from 7034 request hero_id=%u source_job=%llu state=%u game_state=%u",
                    GBE_local_lobby.owner_hero_id,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                GBE_PublishSharedDotaLobbyState("7034_connected_player_hero");

                if (is_server && gc_profile == GC_PROFILE_DOTA2) {
                    Steam_Client *steam_client = get_steam_client();
                    Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;
                    const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
                    if (client_gc && owner_steam64 != 0ull) {
                        const CSteamID owner_steam_id(owner_steam64);
                        const auto &client_items = client_gc->get_items();
                        // Push to server GC so remote players see host cosmetics
                        if (GBE_PushDotaPlayerEquippedItemsCacheToGC(this, owner_steam_id, client_items, true, "7034_owner_hero_known_server")) {
                            GBE_GC_DebugLog(
                                "GC_DOTA_DIRECT",
                                "replayed host equipped items to server GC after owner hero became known: steam64=%llu hero_id=%u source_job=%llu",
                                static_cast<unsigned long long>(owner_steam64),
                                GBE_local_lobby.owner_hero_id,
                                static_cast<unsigned long long>(source_job)
                            );
                        }
                    }
                }
            }

            if (request_shape.has_connected_steam_id && request_shape.connected_steam_id != 0ull) {
                if (GBE_SetDotaLobbyMemberConnected(request_shape.connected_steam_id, true)) {
                    GBE_PublishSharedDotaLobbyState("7034_connected_player");
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "marked connected player from 7034 steam_id=%llu source_job=%llu state=%u game_state=%u",
                        static_cast<unsigned long long>(request_shape.connected_steam_id),
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                }
            }

            if (request_shape.has_disconnected_steam_id && request_shape.disconnected_steam_id != 0ull) {
                if (GBE_SetDotaLobbyMemberConnected(request_shape.disconnected_steam_id, false)) {
                    GBE_PublishSharedDotaLobbyState("7034_disconnected_player");
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "marked disconnected player from 7034 steam_id=%llu source_job=%llu state=%u game_state=%u",
                        static_cast<unsigned long long>(request_shape.disconnected_steam_id),
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                }
            }

            if (GBE_local_lobby.state == 1u &&
                GBE_local_lobby.game_state == 0u &&
                GBE_local_lobby.launch_phase >= GBE_kDotaLaunchPhaseSetupSynced &&
                GBE_local_lobby.launch_4511_seen) {
                if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after matched 4511/7034", request_emsg, source_job, "7034_launch_run_after_4511"))
                    queued_runtime_lobby_update = true;
            }

            if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u) {
                const std::string request_summary = GBE_FormatDota7034Summary(body, body_size);
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "consumed req=%u source_job=%llu note=prelaunch 7034 observed before RUN apply active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_phase=%s summary=%s",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.active ? 1u : 0u,
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    static_cast<unsigned long long>(GBE_local_lobby.match_id),
                    static_cast<unsigned long long>(GBE_local_lobby.server_id),
                    GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
                    request_summary.c_str()
                );
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "consumed req=%u source_job=%llu note=runtime 7034 active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu summary=%s",
                request_emsg,
                static_cast<unsigned long long>(source_job),
                GBE_local_lobby.active ? 1u : 0u,
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                static_cast<unsigned long long>(GBE_local_lobby.match_id),
                static_cast<unsigned long long>(GBE_local_lobby.server_id),
                GBE_FormatDota7034Summary(body, body_size).c_str()
            );

            const bool request_advances_to_hero_selection = request_shape.has_game_state && request_shape.game_state >= 2u;
            const bool request_advances_to_strategy_time =
                (request_shape.has_game_state && request_shape.game_state >= 3u) ||
                (request_shape.has_send_reason && request_shape.send_reason == 10u);

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 1u) {
                if (!GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 wait_for_players", request_emsg, source_job, 2u, 1u))
                    return true;
                queued_runtime_lobby_update = true;
                if (request_advances_to_hero_selection) {
                    uint32 remote_count = 0u;
                    uint32 connected_remote_count = 0u;
                    if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(2u, &remote_count, &connected_remote_count)) {
                        GBE_GC_DebugLog(
                            "GC_DOTA_DIRECT",
                            "holding LAN hero_selection req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                            request_emsg,
                            static_cast<unsigned long long>(source_job),
                            connected_remote_count,
                            remote_count,
                            GBE_local_lobby.state,
                            GBE_local_lobby.game_state,
                            GBE_FormatDota7034Summary(body, body_size).c_str()
                        );
                    } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 hero_selection", request_emsg, source_job, 2u, 2u)) {
                        queued_runtime_lobby_update = true;
                    }
                }
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 0u &&
                    GBE_local_lobby.launch_phase >= GBE_kDotaLaunchPhaseRunQueued) {
                if (GBE_TryQueueDotaPrelaunch021("runtime wait_for_players after 7034", request_emsg, source_job))
                    queued_runtime_lobby_update = true;
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 2u && request_advances_to_strategy_time) {
                uint32 remote_count = 0u;
                uint32 connected_remote_count = 0u;
                if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "holding LAN strategy_time req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                        request_emsg,
                        static_cast<unsigned long long>(source_job),
                        connected_remote_count,
                        remote_count,
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        GBE_FormatDota7034Summary(body, body_size).c_str()
                    );
                } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8330/7034 strategy_time", request_emsg, source_job, 2u, 3u)) {
                    queued_runtime_lobby_update = true;
                }
            }

            if (GBE_local_lobby.state == 2u &&
                GBE_local_lobby.game_state == 2u &&
                request_shape.has_game_state && request_shape.game_state == 2u &&
                request_shape.has_send_reason && request_shape.send_reason == 2u &&
                GBE_local_lobby.game_mode == 1u) {
                uint32 remote_count = 0u;
                uint32 connected_remote_count = 0u;
                if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "holding LAN AP fallback strategy_time req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                        request_emsg,
                        static_cast<unsigned long long>(source_job),
                        connected_remote_count,
                        remote_count,
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        GBE_FormatDota7034Summary(body, body_size).c_str()
                    );
                } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime AP hero_selection fallback strategy_time", request_emsg, source_job, 2u, 3u, 1.0)) {
                    queued_runtime_lobby_update = true;
                }
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 3u) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "consumed req=%u source_job=%llu note=skip synthetic official 032 follow-up and preserve strategy_time state=%u game_state=%u",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                queued_runtime_lobby_update = true;
            }

            if (!(GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 10u)) {
                if (GBE_SendDotaPracticeLobbyDetailsUpdate(false, nullptr, "7034_launch_poll")) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "replying req=%u resp=%u source_job=%llu note=7034 direct poll uses runtime 26 fallback state=%u game_state=%u",
                        request_emsg,
                        GBE_kDotaPracticeLobbyDetailsUpdate,
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                    queued_runtime_lobby_update = true;
                }
            }

            if (queued_runtime_lobby_update) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "continuing req=%u source_job=%llu with connected players reply after runtime 26 updates state=%u game_state=%u",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
            }
        }

        const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "parsed req=%u source_job=%llu body_size=%zu summary=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_FormatDota7034Summary(body, body_size).c_str()
        );

        // [FIX] Re-push host equipped items when game_state reaches TEAM_SHOWCASE (4).
        // On a listen server the login CacheSubscribed establishes the host's SO cache
        // with 27k items (no equipped_state) in the shared cache.  The equip-forward
        // CacheSubscribed arrives during STRATEGY_TIME before hero spawn, so the server
        // engine sees [in cache] and does not create wearables.  By re-pushing at
        // TEAM_SHOWCASE (when the server engine is about to spawn heroes), we give it
        // a fresh CacheSubscribed with only equipped items so wearables are created.
        if (is_server && !GBE_dota_host_showcase_equip_pushed &&
            request_shape.has_game_state && request_shape.game_state >= 4u &&
            GBE_local_lobby.active && GBE_local_lobby.state == 2u) {
            Steam_Client *steam_client_ptr = get_steam_client();
            Steam_Game_Coordinator *client_gc_ptr = steam_client_ptr ? steam_client_ptr->steam_game_coordinator : nullptr;
            const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
            if (client_gc_ptr && owner_steam64 != 0ull) {
                const CSteamID owner_steam_id(owner_steam64);
                const auto &client_items = client_gc_ptr->get_items();
                if (GBE_PushDotaPlayerEquippedItemsCacheToGC(this, owner_steam_id, client_items, true, "7034_showcase_host_equip_repush")) {
                    GBE_dota_host_showcase_equip_pushed = true;
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "re-pushed host equipped items at TEAM_SHOWCASE: steam64=%llu request_game_state=%u lobby_game_state=%u",
                        static_cast<unsigned long long>(owner_steam64),
                        request_shape.game_state,
                        GBE_local_lobby.game_state
                    );
                }
            }
        }

        std::string response_message;
        if (!GBE_BuildDota7034ConnectedPlayersResponsePayload(
                GBE_GetDotaLobbyOwnerSteamId(),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                GBE_local_lobby.owner_team,
                GBE_local_lobby.owner_slot,
                GBE_local_lobby.members,
                request_shape,
                has_source_job,
                source_job,
                response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7034u);
            return true;
        }

        size_t response_body_offset = 8u;
        if (response_message.size() >= 8u) {
            uint32 response_header_length = 0;
            std::memcpy(&response_header_length, response_message.data() + 4, sizeof(response_header_length));
            response_body_offset += response_header_length;
        }
        const uint8 *response_body = response_body_offset <= response_message.size()
            ? reinterpret_cast<const uint8 *>(response_message.data() + response_body_offset)
            : nullptr;
        const size_t response_body_size = response_body_offset <= response_message.size()
            ? (response_message.size() - response_body_offset)
            : 0u;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7034 connected players game_state=%u team=%u slot=%u summary=%s",
            request_emsg,
            7034u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            GBE_local_lobby.game_state,
            GBE_local_lobby.owner_team,
            GBE_local_lobby.owner_slot,
            GBE_FormatDota7034Summary(response_body, response_body_size).c_str()
        );
        push_incoming_now(7034u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8744u) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed req=%u source_job=%llu body_size=%zu fields=%s body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_FormatProtoTopLevelFieldSummary(body, body_size).c_str(),
            GBE_FormatHexPrefix(body, body_size, 32).c_str()
        );
    }

    if (request_emsg == GBE_kDotaCacheSubscriptionRefresh) {
        uint64 requested_owner_type = 0;
        uint64 requested_owner_id = 0;
        std::string owner_soid;
        if (GBE_ExtractProtoFieldBytes(body, body_size, GBE_FindProtoField(body, body_size, 2u), owner_soid)) {
            GBE_ExtractProtoFieldUint64(
                reinterpret_cast<const uint8 *>(owner_soid.data()),
                owner_soid.size(),
                GBE_FindProtoField(reinterpret_cast<const uint8 *>(owner_soid.data()), owner_soid.size(), 1u),
                requested_owner_type);
            GBE_ExtractProtoFieldUint64(
                reinterpret_cast<const uint8 *>(owner_soid.data()),
                owner_soid.size(),
                GBE_FindProtoField(reinterpret_cast<const uint8 *>(owner_soid.data()), owner_soid.size(), 2u),
                requested_owner_id);
        }

        const bool matches_lobby_owner =
            GBE_local_lobby.active &&
            requested_owner_type == 3u &&
            requested_owner_id != 0 &&
            requested_owner_id == GBE_local_lobby.lobby_id;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed req=%u source_job=%llu note=cache subscription refresh owner_type=%llu owner_id=%llu active=%u lobby_id=%llu state=%u game_state=%u body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(requested_owner_type),
            static_cast<unsigned long long>(requested_owner_id),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            GBE_FormatHexPrefix(body, body_size, 32).c_str()
        );

        if (matches_lobby_owner) {
            std::string response_message;
            if (!GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
                    GBE_local_lobby.lobby_id,
                    GBE_local_lobby.has_cache_version,
                    GBE_local_lobby.cache_version,
                    GBE_local_lobby.has_cache_service_id,
                    GBE_local_lobby.cache_service_id,
                    GBE_local_lobby.cache_service_list,
                    GBE_local_lobby.has_cache_sync_version,
                    GBE_local_lobby.cache_sync_version,
                    response_message)) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "failed building reply req=%u resp=%u lobby_id=%llu",
                    request_emsg,
                    GBE_kDotaCacheSubscribedUpToDate,
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
                );
                return true;
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "replying req=%u resp=%u source_job=%llu size=%zu note=cache subscription refresh acknowledged owner_type=%llu owner_id=%llu version_present=%u service_id_present=%u service_list_count=%zu sync_version_present=%u",
                request_emsg,
                GBE_kDotaCacheSubscribedUpToDate,
                static_cast<unsigned long long>(source_job),
                response_message.size(),
                static_cast<unsigned long long>(requested_owner_type),
                static_cast<unsigned long long>(requested_owner_id),
                GBE_local_lobby.has_cache_version ? 1u : 0u,
                GBE_local_lobby.has_cache_service_id ? 1u : 0u,
                GBE_local_lobby.cache_service_list.size(),
                GBE_local_lobby.has_cache_sync_version ? 1u : 0u
            );
            push_incoming_now(GBE_kDotaCacheSubscribedUpToDate | GBE_kProtoMask, response_message);
            return true;
        }
    }

    // Handle CMsgLeaverDetected (7072) from game server
    // When a player disconnects and later abandons (or the abandon timer expires),
    // the game server sends this message. We update the member's leaver_status
    // and push a lobby update so the Dota client sees the transition from
    // DISCONNECTED to ABANDONED (with left_member_indices updated).
    if (request_emsg == GBE_kDotaLeaverDetected) {
        if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "ignoring 7072 because no local lobby is active");
            return true;
        }

        // Parse steam_id (field 1, fixed64) and leaver_status (field 2, varint)
        uint64 leaver_steam_id = 0ull;
        uint32 leaver_status = 0u;
        uint32 disconnect_reason = 0u;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), leaver_steam_id);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), leaver_status);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 6u), disconnect_reason);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "handling req=7072 LeaverDetected steam_id=%llu leaver_status=%u disconnect_reason=%u lobby_id=%llu state=%u game_state=%u",
            static_cast<unsigned long long>(leaver_steam_id),
            leaver_status,
            disconnect_reason,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );

        if (leaver_steam_id != 0ull && leaver_status != 0u) {
            bool updated = false;
            for (GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
                if (member.steam_id == leaver_steam_id) {
                    if (member.leaver_status != leaver_status) {
                        member.leaver_status = leaver_status;
                        member.connected = false;
                        updated = true;
                        GBE_GC_DebugLog(
                            "GC_DOTA_DIRECT",
                            "updated member leaver_status steam_id=%llu leaver_status=%u",
                            static_cast<unsigned long long>(leaver_steam_id),
                            leaver_status
                        );
                    }
                    break;
                }
            }

            if (updated) {
                GBE_PublishSharedDotaLobbyState("7072_leaver_detected");
                GBE_SendDotaPracticeLobbyDetailsUpdate(false, nullptr, "7072_leaver_detected");
            }
        }

        return true;
    }

    if (request_emsg == GBE_kDotaGameMatchSignOutPermissionRequest) {
        std::string response_message;
        if (!GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, GBE_kDotaGameMatchSignOutPermissionResponse);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=signout permission granted",
            request_emsg,
            GBE_kDotaGameMatchSignOutPermissionResponse,
            static_cast<unsigned long long>(source_job),
            response_message.size()
        );
        push_incoming_now(GBE_kDotaGameMatchSignOutPermissionResponse | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == GBE_kDotaSubmitPlayerReportV2) {
        std::string response_message;
        if (!GBE_BuildDotaSubmitPlayerReportResponseV2Payload(body, body_size, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, GBE_kDotaSubmitPlayerReportResponseV2);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=submit player report v2 success",
            request_emsg,
            GBE_kDotaSubmitPlayerReportResponseV2,
            static_cast<unsigned long long>(source_job),
            response_message.size()
        );
        push_incoming_now(GBE_kDotaSubmitPlayerReportResponseV2 | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 4506) {
        // If we are stuck at state=1 (SERVERSETUP) because 4508 never arrived
        // (dedicated server did not restart between matches), use 4506 as the
        // signal to advance the launch to RUN.  This is safe because:
        //  - If 4508 already advanced us to state=2, the state==1 check fails.
        //  - 4506 is "server available acknowledgement" so the server IS ready.
        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "4506 advancing stalled launch: lobby_id=%llu state=%u launch_phase=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase)
            );
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 4506 stall recovery", request_emsg, source_job, "4506_launch_run"))
                return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=server available acknowledgement body_size=%zu active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
        return true;
    }

    if (request_emsg == GBE_kSteamTicketAuthComplete) {
        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 5429", request_emsg, source_job, "5429_launch_run"))
                return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=ticket auth complete body_size=%zu active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
        return true;
    }

    if (request_emsg == 8870) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=official 8870 launch marker without pending gate active=%u lobby_id=%llu state=%u game_state=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        return true;
    }

    if (request_emsg == 4511) {
        uint64 lobby_id = 0;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), lobby_id);

        const bool matches_local_lobby = (lobby_id != 0 && lobby_id == GBE_local_lobby.lobby_id);
        if (matches_local_lobby) {
            if (!GBE_local_lobby.launch_4511_seen) {
                GBE_local_lobby.launch_4511_seen = true;
                GBE_PublishSharedDotaLobbyState("4511_lan_server_available_seen");
            }
            GBE_TrySyncDotaLobbyServerIdFromGameServer("4511_lan_server_available");
        }

        if (matches_local_lobby && !incoming_messages.empty()) {
            GCMessageAvailable_t data{};
            data.m_nMessageSize = static_cast<uint32>(incoming_messages.front().msg_body.size());
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
            GBE_GC_DebugLog(
                "GC_CALLBACK",
                "reposted GCMessageAvailable_t after 4511 lobby_id=%llu queued_emsg=%u queue_size=%zu size=%u",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_GC_MaskedEMsg(incoming_messages.front().msg_type),
                incoming_messages.size(),
                data.m_nMessageSize
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=lan server available notification without launch gating lobby_id=%llu local_lobby_id=%llu matches_local=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            matches_local_lobby ? 1u : 0u
        );
        return true;
    }

    if (request_emsg == 4508) {
        uint32 public_ip = 0;
        uint32 private_ip = 0;
        uint32 server_port = 0;
        uint32 tv_port = 0;
        uint32 server_type = 0;
        uint32 server_region = 0;
        uint32 relay_slots_max = 0;
        uint32 server_version = 0;
        uint32 server_cluster = 0;
        uint32 assigned_tv_port = 0;
        uint32 allow_custom_games = 0;
        uint32 build_version = 0;

        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 1u), public_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), private_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 3u), server_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 4u), tv_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 7u), server_type);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 8u), server_region);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 13u), relay_slots_max);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 19u), server_version);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 20u), server_cluster);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 22u), assigned_tv_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 23u), allow_custom_games);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 24u), build_version);

        // Extract tv_secret_code from field 18 - needed for SourceTV spectating
        // Try fixed64 first (wire type 1), then varint (wire type 0)
        uint64 tv_secret_code = 0;
        {
            GBE_ProtoFieldView f18 = GBE_FindProtoField(body, body_size, 18u);
            if (f18.found) {
                if (f18.wire_type == 1 && f18.value_size == 8) {
                    std::memcpy(&tv_secret_code, body + f18.value_offset, sizeof(tv_secret_code));
                } else if (f18.wire_type == 0) {
                    size_t off = f18.value_offset;
                    GBE_ReadVarUint64(body, body_size, off, tv_secret_code);
                }
                GBE_GC_DebugLog("GC_DOTA_DIRECT",
                    "4508 field_18 found wire_type=%u value_size=%zu tv_secret_code=0x%llx",
                    f18.wire_type, f18.value_size,
                    static_cast<unsigned long long>(tv_secret_code));
            } else {
                // Field 18 not found - dump all fields for diagnosis
                size_t pos = 0;
                std::string field_list;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe))
                        break;
                    if (!field_list.empty()) field_list += ",";
                    field_list += std::to_string(fn) + ":" + std::to_string(wt);
                }
                GBE_GC_DebugLog("GC_DOTA_DIRECT",
                    "4508 field_18 NOT found body_size=%zu fields=[%s]",
                    body_size, field_list.c_str());
            }
        }

        const uint32 connect_ip = public_ip != 0 ? public_ip : private_ip;
        const std::string runtime_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(connect_ip);
        // 4508 reports the engine's actual listen address — always prefer it over
        // the peer-announce-derived getOwnIP() that was used at launch time.
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 &&
            !runtime_connect.empty() && runtime_connect != GBE_local_lobby.connect) {
            const std::string previous_connect = GBE_local_lobby.connect;
            GBE_local_lobby.connect = runtime_connect;
            if (GBE_shared_dota_lobby_state.valid && GBE_shared_dota_lobby_state.lobby_id == GBE_local_lobby.lobby_id)
                GBE_shared_dota_lobby_state.connect = runtime_connect;

            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted game server address as lobby connect reason=4508_game_server_info lobby_id=%llu previous=%s new=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                previous_connect.c_str(),
                runtime_connect.c_str()
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=game server info notification public_ip=%s private_ip=%s port=%u tv_port=%u assigned_tv_port=%u type=%u region=%u relay_slots=%u version=%u build=%u cluster=%u custom_games=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_FormatIPv4(public_ip).c_str(),
            GBE_FormatIPv4(private_ip).c_str(),
            server_port,
            tv_port,
            assigned_tv_port,
            server_type,
            server_region,
            relay_slots_max,
            server_version,
            build_version,
            server_cluster,
            allow_custom_games
        );

        GBE_TrySyncDotaLobbyServerIdFromGameServer("4508_game_server_info");

        // Store tv_secret_code and tv_port for SourceTV spectating
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            if (tv_secret_code != 0)
                GBE_local_lobby.tv_secret_code = tv_secret_code;
            if (tv_port != 0)
                GBE_local_lobby.tv_port = tv_port;
            GBE_PublishDotaPracticeLobbyMetadata("4508_game_server_info");
        }

        if (GBE_HasDotaLaunchServerSetupSync())
            GBE_MarkDotaLaunchPhase(GBE_kDotaLaunchPhaseSetupSynced, "4508_game_server_info");

        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 4508", request_emsg, source_job, "4508_launch_run"))
                return true;
        }

        return true;
    }

    if (request_emsg == GBE_kSteamGamesPlayedWithDataBlob && GBE_ShouldTrackDotaPracticeLobbyLateSteamChain()) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=late steam chain games played observed without synthetic followup active=%u lobby_id=%llu state=%u game_state=%u body_size=%zu body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            body_size,
            GBE_FormatHexPrefix(body, body_size, 48).c_str()
        );
        return true;
    }

    if (request_emsg == GBE_kSteamAuthList && GBE_ShouldTrackDotaPracticeLobbyLateSteamChain()) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=late steam chain auth list observed without synthetic followup active=%u lobby_id=%llu state=%u game_state=%u body_size=%zu body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            body_size,
            GBE_FormatHexPrefix(body, body_size, 48).c_str()
        );
        return true;
    }

    // Handle k_EMsgClientToGCEquipItems (2569) -> reply msg 26 (SO Cache update) + msg 2570
    // Official flow: client sends 2569, server replies with msg 26 (CMsgSOMultipleObjects
    // containing updated CSOEconItem with new equipped_state) THEN msg 2570.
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
        static uint64_t equip_cache_version = 0;
        if (equip_cache_version == 0) {
            equip_cache_version = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::system_clock::now().time_since_epoch()
                ).count()
            );
        }
        equip_cache_version++;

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
        case 2536:
            template_bytes = GBE_kDota2538Template;
            template_size = sizeof(GBE_kDota2538Template);
            response_emsg = 2538;
            response_note = "2536->2538";
            break;
        case 2617:
            template_bytes = GBE_kDota2618Template;
            template_size = sizeof(GBE_kDota2618Template);
            response_emsg = 2618;
            response_note = "2617->2618";
            break;
        case 8137:
            template_bytes = GBE_kDota8136Template;
            template_size = sizeof(GBE_kDota8136Template);
            response_emsg = 8136;
            response_note = "8137->8136";
            break;
        case 8673:
            template_bytes = GBE_kDota8674Template;
            template_size = sizeof(GBE_kDota8674Template);
            response_emsg = 8674;
            response_note = "8673->8674";
            break;
        case 7197:
            template_bytes = GBE_kDota7198Template;
            template_size = sizeof(GBE_kDota7198Template);
            response_emsg = 7198;
            response_note = "7197->7198";
            break;
        case 8729:
            template_hex = GBE_kDota8730TemplateHex;
            response_emsg = 8730;
            response_note = "8729->8730";
            break;
        case 8744:
            template_hex = GBE_kDotaOfficial8745TemplateHex;
            response_emsg = 8745;
            response_note = "8744->8745";
            break;
        case 8330:
            template_hex = GBE_kDota8331TemplateHex;
            response_emsg = 8331;
            response_note = "8330->8331";
            break;
        case 8676:
            template_bytes = GBE_kDota8677Template;
            template_size = sizeof(GBE_kDota8677Template);
            response_emsg = 8677;
            response_note = "8676->8677 + 8678 update";
            break;
        case 7387: {
            uint64 profile_selector = 0;
            if (!GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), profile_selector)) {
                GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed reading 7387 selector body_size=%zu", body_size);
                return true;
            }

            uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
            GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 2), account_id_field);

            // Always use minimal response with owned=true for ALL event selectors.
            // Previous code had hardcoded templates for 0x20 (owned=0) and 0x37 (owned=1)
            // which caused items bound to event 0x20 to show "Unavailable".
            {
                std::string response_message;
                if (!GBE_BuildDota7388MinimalResponsePayload(
                        static_cast<uint32>(profile_selector),
                        static_cast<uint32>(account_id_field),
                        has_source_job,
                        source_job,
                        response_message)) {
                    GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building minimal 7388 selector=%llu", static_cast<unsigned long long>(profile_selector));
                    return true;
                }

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "replying req=%u resp=%u source_job=%llu size=%zu note=7387 selector=%llu owned=true level=1000 account_id=%u",
                    request_emsg,
                    7388u,
                    static_cast<unsigned long long>(source_job),
                    response_message.size(),
                    static_cast<unsigned long long>(profile_selector),
                    static_cast<unsigned>(account_id_field)
                );
                push_incoming_now(7388u | GBE_kProtoMask, response_message);
                return true;
            }
        }
        case 8078:
            template_bytes = GBE_kDota8079Template;
            template_size = sizeof(GBE_kDota8079Template);
            response_emsg = 8079;
            response_note = "8078->8079";
            break;
        case 8853:
            template_bytes = GBE_kDota8854Template;
            template_size = sizeof(GBE_kDota8854Template);
            response_emsg = 8854;
            response_note = "8853->8854";
            break;
        case 9023:
            template_bytes = GBE_kDota9024Template;
            template_size = sizeof(GBE_kDota9024Template);
            response_emsg = 9024;
            response_note = "9023->9024";
            break;
        case 8218: {
            // CMsgClientToGCGiveTip -> CMsgClientToGCGiveTipResponse
            // Return result=0 (success) so tipping works in-game.
            std::string tip_body;
            GBE_AppendProtoVarIntField(tip_body, 1u, 0u); // result = 0 (success)

            std::string tip_response;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8219u, has_source_job, source_job, tip_body, tip_response);
            push_incoming_now(8219u | GBE_kProtoMask, tip_response);

            GBE_GC_DebugLog("GC_DOTA_DIRECT", "tip request -> success response source_job=%llu", static_cast<unsigned long long>(source_job));
            return true;
        }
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
            auto tll_it = GBE_vpk_loot_data.treasure_to_loot_list.find(crate_def);
            if (tll_it != GBE_vpk_loot_data.treasure_to_loot_list.end()) {
                auto ll_it = GBE_vpk_loot_data.loot_lists.find(tll_it->second);
                if (ll_it != GBE_vpk_loot_data.loot_lists.end()) {
                    for (const auto &entry_name : ll_it->second) {
                        auto def_it = GBE_vpk_loot_data.name_to_def.find(entry_name);
                        if (def_it != GBE_vpk_loot_data.name_to_def.end()) {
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
            auto tll_it = GBE_vpk_loot_data.treasure_to_loot_list.find(item_def);
            if (tll_it != GBE_vpk_loot_data.treasure_to_loot_list.end()) {
                resolved_loot_list = tll_it->second;
            } else {
                // Try tool.usage.loot_list path (gem packs, gifts, etc.)
                auto tool_it = GBE_vpk_loot_data.tool_to_loot_list.find(item_def);
                if (tool_it != GBE_vpk_loot_data.tool_to_loot_list.end()) {
                    resolved_loot_list = tool_it->second;
                }
            }
            if (!resolved_loot_list.empty()) {
                auto ll_it = GBE_vpk_loot_data.loot_lists.find(resolved_loot_list);
                if (ll_it != GBE_vpk_loot_data.loot_lists.end() && !ll_it->second.empty()) {
                    // Pick random item from loot list
                    size_t idx = static_cast<size_t>(rand()) % ll_it->second.size();
                    const std::string &chosen_name = ll_it->second[idx];
                    auto def_it = GBE_vpk_loot_data.name_to_def.find(chosen_name);
                    if (def_it != GBE_vpk_loot_data.name_to_def.end()) {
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
            auto tll_it = GBE_vpk_loot_data.treasure_to_loot_list.find(crate_def);
            if (tll_it != GBE_vpk_loot_data.treasure_to_loot_list.end()) {
                auto ll_it = GBE_vpk_loot_data.loot_lists.find(tll_it->second);
                if (ll_it != GBE_vpk_loot_data.loot_lists.end() && !ll_it->second.empty()) {
                    size_t idx = static_cast<size_t>(rand()) % ll_it->second.size();
                    const std::string &chosen_name = ll_it->second[idx];
                    auto def_it = GBE_vpk_loot_data.name_to_def.find(chosen_name);
                    if (def_it != GBE_vpk_loot_data.name_to_def.end()) {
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
            auto bc_it = GBE_vpk_loot_data.bundle_contents.find(bundle_def);
            if (bc_it != GBE_vpk_loot_data.bundle_contents.end()) {
                for (const auto &item_name : bc_it->second) {
                    auto def_it = GBE_vpk_loot_data.name_to_def.find(item_name);
                    if (def_it != GBE_vpk_loot_data.name_to_def.end()) {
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
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "no replay template req=%u source_job=%llu body_size=%zu body_prefix=%s",
                request_emsg,
                static_cast<unsigned long long>(source_job),
                body_size,
                GBE_FormatHexPrefix(body, body_size, 32).c_str()
            );
            return false;
    }

    std::string decoded_template;
    if (template_hex != nullptr) {
        if (!GBE_DecodeHexString(template_hex, decoded_template)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed decoding replay template req=%u resp=%u", request_emsg, response_emsg);
            return true;
        }

        template_bytes = reinterpret_cast<const uint8 *>(decoded_template.data());
        template_size = decoded_template.size();
    }

    const bool mirror_source_job_to_target = has_source_job;

    std::string response_message;
    if (!GBE_BuildDotaDirectReplayMessage(
            template_bytes,
            template_size,
            settings->get_local_steam_id().GetAccountID(),
            settings->get_local_steam_id().ConvertToUint64(),
            replace_account,
            replace_steam_id,
            mirror_source_job_to_target,
            source_job,
            request_emsg,
            response_emsg,
            body_size,
            response_note,
            response_message)) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building replay req=%u resp=%u", request_emsg, response_emsg);
        return true;
    }

    if (request_emsg == 8744u) {
        size_t response_body_offset = 8u;
        if (response_message.size() >= 8u) {
            uint32 response_header_length = 0;
            std::memcpy(&response_header_length, response_message.data() + 4, sizeof(response_header_length));
            response_body_offset += response_header_length;
        }
        const uint8 *response_body = response_body_offset <= response_message.size()
            ? reinterpret_cast<const uint8 *>(response_message.data() + response_body_offset)
            : nullptr;
        const size_t response_body_size = response_body_offset <= response_message.size()
            ? (response_message.size() - response_body_offset)
            : 0u;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed resp=%u for req=%u source_job=%llu body_size=%zu fields=%s body_prefix=%s",
            response_emsg,
            request_emsg,
            static_cast<unsigned long long>(source_job),
            response_body_size,
            GBE_FormatProtoTopLevelFieldSummary(response_body, response_body_size).c_str(),
            GBE_FormatHexPrefix(response_body, response_body_size, 32).c_str()
        );
    }

    GBE_GC_DebugLog("GC_DOTA_DIRECT", "replying req=%u resp=%u source_job=%llu size=%zu note=%s", request_emsg, response_emsg, static_cast<unsigned long long>(source_job), response_message.size(), response_note);
    push_incoming_now(response_emsg | GBE_kProtoMask, response_message);

    if (request_emsg == 8676) {
        std::string followup_message;
        if (!GBE_BuildDotaDirectReplayMessage(
                GBE_kDota8678Template,
                sizeof(GBE_kDota8678Template),
                settings->get_local_steam_id().GetAccountID(),
                settings->get_local_steam_id().ConvertToUint64(),
                false,
                false,
                false,
                0,
                request_emsg,
                8678u,
                body_size,
                "8676 followup 8678",
                followup_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building 8678 followup after 8676");
            return true;
        }

        GBE_GC_DebugLog("GC_DOTA_DIRECT", "queueing followup req=%u resp=%u size=%zu note=member.zip unsolicited update", request_emsg, 8678u, followup_message.size());
        push_incoming_now(8678u | GBE_kProtoMask, followup_message);
    }

    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyCreateRequest(const std::string &request_body, uint64 request_job_id, bool wrapped, const std::string *outer_session_field_raw)
{
    ResetGCMemory("7038_create", true, true);

    GBE_local_lobby = GBE_LocalLobby{};
    GBE_local_lobby.active = true;
    GBE_local_lobby.lobby_id = GBE_GenerateDotaLobbyId();
    GBE_local_lobby.lan = true;
    GBE_local_lobby.fill_with_bots = true;
    GBE_local_lobby.bot_difficulty_dire = 4;
    GBE_local_lobby.owner_steam_id = settings->get_local_steam_id().ConvertToUint64();
    GBE_local_lobby.owner_account_id = settings->get_local_steam_id().GetAccountID();
    GBE_local_lobby.owner_name = std::string(settings->get_local_name());
    GBE_local_lobby.owner_team = GBE_kDotaTeamGoodGuys;
    GBE_local_lobby.owner_slot = 1;
    GBE_DotaLobbyMemberState owner_member{};
    owner_member.steam_id = GBE_local_lobby.owner_steam_id;
    owner_member.account_id = GBE_local_lobby.owner_account_id;
    owner_member.team = GBE_local_lobby.owner_team;
    owner_member.slot = GBE_local_lobby.owner_slot;
    owner_member.connected = false;
    GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, owner_member);

    GBE_DotaPracticeLobbyCreateRequest request{};
    if (GBE_ParseDotaPracticeLobbyCreateBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        if (request.has_lobby_details) {
            const GBE_DotaPracticeLobbyDetailsRequest &details = request.lobby_details;
            if (details.has_room_name)
                GBE_local_lobby.room_name = details.room_name;
            if (details.has_server_region)
                GBE_local_lobby.server_region = details.server_region;
            if (details.has_lan)
                GBE_local_lobby.lan = details.lan;
            if (details.has_lan_host_ping_location)
                GBE_local_lobby.lan_host_ping_location = details.lan_host_ping_location;
            if (details.has_game_mode)
                GBE_local_lobby.game_mode = details.game_mode;
            if (details.has_bot_difficulty_radiant)
                GBE_local_lobby.bot_difficulty_radiant = details.bot_difficulty_radiant;
            if (details.has_allow_cheats)
                GBE_local_lobby.allow_cheats = details.allow_cheats;
            if (details.has_fill_with_bots)
                GBE_local_lobby.fill_with_bots = details.fill_with_bots;
            if (details.has_allow_spectating)
                GBE_local_lobby.allow_spectating = details.allow_spectating;
            if (details.has_visibility)
                GBE_local_lobby.visibility = details.visibility;
            if (details.has_bot_difficulty_dire)
                GBE_local_lobby.bot_difficulty_dire = details.bot_difficulty_dire;
            if (details.has_bot_radiant)
                GBE_local_lobby.bot_radiant = details.bot_radiant;
            if (details.has_bot_dire)
                GBE_local_lobby.bot_dire = details.bot_dire;
            if (details.has_pass_key)
                GBE_local_lobby.pass_key = details.pass_key;
        }

        if (request.has_pass_key && GBE_local_lobby.pass_key.empty())
            GBE_local_lobby.pass_key = request.pass_key;
    }

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking) {
        CSteamID generic_lobby_id = steam_client->steam_matchmaking->CreateLobbyImmediate(k_ELobbyTypeInvisible, 10);
        if (generic_lobby_id.IsLobby())
            GBE_local_lobby.generic_lobby_id = generic_lobby_id.ConvertToUint64();
    }

    GBE_SyncSettingsLobbyFromGenericLobby("7038_create");
    GBE_PublishSharedDotaLobbyState("7038_create");
    GBE_PublishDotaPracticeLobbyMetadata("7038_create");

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] State creating path=%s request_job=%llu NewLobbyID=%llu GenericLobbyID=%llu room=%s server_region=%u lan=%u lan_ping=%s mode=%u pass_len=%zu",
        wrapped ? "wrapped" : "direct",
        static_cast<unsigned long long>(request_job_id),
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        GBE_local_lobby.room_name.c_str(),
        GBE_local_lobby.server_region,
        GBE_local_lobby.lan ? 1u : 0u,
        GBE_local_lobby.lan_host_ping_location.c_str(),
        GBE_local_lobby.game_mode,
        GBE_local_lobby.pass_key.size()
    );

    std::string response_24;
    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    if (!GBE_BuildCurrentDotaPracticeLobbyCacheSubscribedTemplateReplay(GBE_GetDotaLobbyOwnerName(), response_24)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building template 24 cache update for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    std::string response_7055;
    if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        std::string wrapped_24;
        if (!GBE_BuildWrappedDotaReplayMessage(response_24, *outer_session_field_raw, steam_id, wrapped_24)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 24 cache update for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        GBE_RecordDotaLobbyCacheSubscriptionState(response_24, "7038_create_wrapped");
        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_24);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent wrapped 24 cache update with NewLobbyID=%llu size=%zu body_prefix=%s packet_prefix=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            wrapped_24.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_24.data()), response_24.size(), 32).c_str(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(wrapped_24.data()), wrapped_24.size(), 32).c_str()
        );

        std::string wrapped_7055;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7055, *outer_session_field_raw, steam_id, wrapped_7055)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7055 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7055);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent wrapped 7055 with NewLobbyID=%llu request_job=%llu size=%zu body_prefix=%s packet_prefix=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            static_cast<unsigned long long>(request_job_id),
            wrapped_7055.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_7055.data()), response_7055.size(), 32).c_str(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(wrapped_7055.data()), wrapped_7055.size(), 32).c_str()
        );

    } else {
        GBE_RecordDotaLobbyCacheSubscriptionState(response_24, "7038_create_direct");
        push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent direct 24 cache update with NewLobbyID=%llu size=%zu body_prefix=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            response_24.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_24.data()), response_24.size(), 32).c_str()
        );

        push_incoming_now(GBE_kDotaPracticeLobbyResponse | GBE_kProtoMask, response_7055);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent direct 7055 with NewLobbyID=%llu request_job=%llu size=%zu body_prefix=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            static_cast<unsigned long long>(request_job_id),
            response_7055.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_7055.data()), response_7055.size(), 32).c_str()
        );
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Skipping initial 26 details update for 7038 to match official create flow LobbyID=%llu",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
    );

    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaLobbyListRequest(bool has_request_job, uint64 request_job_id, bool wrapped, const std::string *outer_session_field_raw)
{
    const bool finishing_leave = GBE_local_lobby.pending_leave_after_7040 && GBE_local_lobby.pending_leave_lobby_id != 0;
    const uint64 leaving_lobby_id = GBE_local_lobby.pending_leave_lobby_id;

    std::string response_25;
    if (finishing_leave && !GBE_BuildDotaLobbyCacheUnsubscribedPayload(leaving_lobby_id, response_25)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building delayed 25 for 7040 LobbyID=%llu", static_cast<unsigned long long>(leaving_lobby_id));
        return true;
    }

    std::vector<GBE_LocalLobby> lobby_snapshots;
    if (!finishing_leave)
        lobby_snapshots = GBE_GetDotaGenericLobbySnapshots("8011_lobby_list");
    if (!finishing_leave && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
        const uint64 local_lobby_id = GBE_local_lobby.lobby_id;
        const bool already_included = std::any_of(lobby_snapshots.begin(), lobby_snapshots.end(), [local_lobby_id](const GBE_LocalLobby &snapshot) {
            return snapshot.lobby_id == local_lobby_id;
        });
        if (!already_included)
            lobby_snapshots.push_back(GBE_local_lobby);
    }

    std::vector<std::string> entries;
    for (const GBE_LocalLobby &snapshot : lobby_snapshots) {
        entries.push_back(GBE_BuildDotaPracticeLobbyListEntryBody(
            snapshot.lobby_id,
            snapshot.owner_account_id != 0u ? snapshot.owner_account_id : settings->get_local_steam_id().GetAccountID(),
            snapshot.owner_name.empty() ? std::string(settings->get_local_name()) : snapshot.owner_name,
            snapshot.room_name,
            snapshot.game_mode,
            snapshot.server_region,
            !snapshot.pass_key.empty(),
            1u,
            10u,
            snapshot.lan_host_ping_location));
    }

    std::string response_8012;
    if (!GBE_BuildDotaLobbyListResponsePayload(entries, response_8012)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 8012 lobby list response active=%u finishing_leave=%u", GBE_local_lobby.active ? 1u : 0u, finishing_leave ? 1u : 0u);
        return true;
    }

    if (wrapped && !outer_session_field_raw) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 8012 lobby list");
        return true;
    }

    if (finishing_leave) {
        if (wrapped) {
            std::string wrapped_25;
            if (GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_25))
                push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_25);
        } else {
            push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
        }
        ResetGCMemory("7040_leave_after_lobby_list", true, false);
    }

    if (wrapped) {
        std::string wrapped_8012;
        if (!GBE_BuildWrappedDotaReplayMessage(response_8012, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_8012)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 8012 lobby list response");
            return true;
        }
        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_8012);
    } else {
        push_incoming_now(GBE_kDotaLobbyListResponse | GBE_kProtoMask, response_8012);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Sent lobby list response 8012 entries=%zu finishing_leave=%u request_job=%llu has_job=%u wrapped=%d",
        entries.size(),
        finishing_leave ? 1u : 0u,
        static_cast<unsigned long long>(request_job_id),
        has_request_job ? 1u : 0u,
        wrapped ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaFriendPracticeLobbyListRequest(bool wrapped, const std::string *outer_session_field_raw)
{
    std::vector<std::string> entries;
    const std::vector<GBE_LocalLobby> lobby_snapshots = GBE_GetDotaGenericLobbySnapshots("7111_friend_lobby_list");
    for (const GBE_LocalLobby &snapshot : lobby_snapshots) {
        entries.push_back(GBE_BuildDotaPracticeLobbyListEntryBody(
            snapshot.lobby_id,
            snapshot.owner_account_id != 0u ? snapshot.owner_account_id : settings->get_local_steam_id().GetAccountID(),
            snapshot.owner_name.empty() ? std::string(settings->get_local_name()) : snapshot.owner_name,
            snapshot.room_name,
            snapshot.game_mode,
            snapshot.server_region,
            !snapshot.pass_key.empty(),
            1u,
            10u,
            snapshot.lan_host_ping_location));
    }

    std::string response_7112;
    if (!GBE_BuildDotaFriendPracticeLobbyListResponsePayload(entries, response_7112)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7112 friend practice lobby list response");
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7112 friend lobby list");
            return true;
        }

        std::string wrapped_7112;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7112, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7112)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7112 friend lobby list response");
            return true;
        }
        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7112);
    } else {
        push_incoming_now(GBE_kDotaFriendPracticeLobbyListResponse | GBE_kProtoMask, response_7112);
    }

    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Sent friend practice lobby list response 7112 entries=%zu wrapped=%d", entries.size(), wrapped ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyJoinRequest(const std::string &request_body, uint64 request_job_id, bool has_request_job, bool wrapped, const std::string *outer_session_field_raw, bool send_join_response)
{
    GBE_DotaPracticeLobbyJoinRequest request{};
    if (!GBE_ParseDotaPracticeLobbyJoinBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7044 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    CSteamID matched_generic_lobby_id = k_steamIDNil;
    GBE_LocalLobby matched_lobby{};
    const bool matched_generic_lobby = request.has_lobby_id && request.lobby_id != 0 &&
        GBE_FindDotaGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "7044_join");

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_local_lobby = GBE_LocalLobby{};
        GBE_local_lobby.active = true;
        GBE_local_lobby.lobby_id = request.has_lobby_id && request.lobby_id != 0 ? request.lobby_id : GBE_GenerateDotaLobbyId();
        GBE_local_lobby.owner_steam_id = settings->get_local_steam_id().ConvertToUint64();
        GBE_local_lobby.owner_account_id = settings->get_local_steam_id().GetAccountID();
        GBE_local_lobby.owner_name = std::string(settings->get_local_name());
        GBE_local_lobby.owner_team = GBE_kDotaTeamGoodGuys;
        GBE_local_lobby.owner_slot = 1u;
        GBE_local_lobby.game_mode = 2u;
        GBE_local_lobby.server_region = 15u;
        GBE_local_lobby.allow_spectating = true;
        GBE_local_lobby.bot_difficulty_dire = 4u;
        GBE_local_lobby.room_name = "Lobby";
    } else if (request.has_lobby_id && request.lobby_id != 0) {
        GBE_local_lobby.lobby_id = request.lobby_id;
    }

    if (matched_generic_lobby) {
        GBE_local_lobby.generic_lobby_id = matched_generic_lobby_id.ConvertToUint64();
        GBE_local_lobby.room_name = matched_lobby.room_name;
        GBE_local_lobby.game_mode = matched_lobby.game_mode;
        GBE_local_lobby.server_region = matched_lobby.server_region;
        GBE_local_lobby.lan = matched_lobby.lan;
        GBE_local_lobby.lan_host_ping_location = matched_lobby.lan_host_ping_location;
        GBE_local_lobby.pass_key = matched_lobby.pass_key;
        GBE_local_lobby.owner_account_id = matched_lobby.owner_account_id;
        GBE_local_lobby.owner_name = matched_lobby.owner_name;
        if (matched_lobby.owner_steam_id != 0ull)
            GBE_local_lobby.owner_steam_id = matched_lobby.owner_steam_id;
        GBE_local_lobby.owner_team = matched_lobby.owner_team;
        GBE_local_lobby.owner_slot = matched_lobby.owner_slot;
        GBE_local_lobby.members = matched_lobby.members;
        GBE_DotaLobbyMemberState owner_member{};
        owner_member.steam_id = GBE_local_lobby.owner_steam_id;
        owner_member.account_id = GBE_local_lobby.owner_account_id;
        owner_member.team = GBE_local_lobby.owner_team;
        owner_member.slot = GBE_local_lobby.owner_slot;
        owner_member.hero_id = GBE_local_lobby.owner_hero_id;
        owner_member.connected = GBE_local_lobby.owner_connected || GBE_local_lobby.state == 3u;
        GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, owner_member);
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking)
            steam_client->steam_matchmaking->JoinLobby(matched_generic_lobby_id);
        GBE_SyncSettingsLobbyFromGenericLobby("7044_join_generic");
    }

    GBE_DotaLobbyMemberState local_member{};
    local_member.steam_id = settings->get_local_steam_id().ConvertToUint64();
    local_member.account_id = settings->get_local_steam_id().GetAccountID();
    local_member.team = GBE_kDotaTeamPlayerPool;
    local_member.slot = 0u;
    local_member.connected = false;
    for (const GBE_DotaLobbyMemberState &member : matched_lobby.members) {
        if (member.steam_id == local_member.steam_id) {
            GBE_local_lobby.seen_local_in_generic_lobby = true;
            break;
        }
    }
    GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, local_member);

    if (request.has_pass_key)
        GBE_local_lobby.pass_key = request.pass_key;
    GBE_PublishDotaPracticeLobbyLocalMemberData("7044_join");
    GBE_PublishSharedDotaLobbyState("7044_join");

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Preparing 7044 cache update LobbyID=%llu owner_steam=%llu local_steam=%llu members=%zu matched_generic_members=%zu",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.owner_steam_id),
        static_cast<unsigned long long>(local_member.steam_id),
        GBE_local_lobby.members.size(),
        matched_lobby.members.size()
    );

    std::string response_24;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(GBE_local_lobby, GBE_GetDotaLobbyOwnerName(), response_24)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 24 cache update for 7044 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    std::string response_7113;
    if (send_join_response) {
        if (!GBE_BuildDotaPracticeLobbyJoinResponsePayload(has_request_job, request_job_id, 0u, response_7113)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7113 join response LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7044 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        std::string wrapped_24;
        std::string wrapped_7113;
        if (!GBE_BuildWrappedDotaReplayMessage(response_24, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_24) ||
            (send_join_response && !GBE_BuildWrappedDotaReplayMessage(response_7113, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7113))) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7044 responses LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }
        GBE_RecordDotaLobbyCacheSubscriptionState(response_24, "7044_join_wrapped");
        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_24);
        if (send_join_response)
            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7113);
    } else {
        GBE_RecordDotaLobbyCacheSubscriptionState(response_24, "7044_join_direct");
        push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
        if (send_join_response)
            push_incoming_now(GBE_kDotaPracticeLobbyJoinResponse | GBE_kProtoMask, response_7113);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Joined practice lobby via 7044 LobbyID=%llu generic_lobby_id=%llu matched_generic=%u request_job=%llu has_job=%u pass_len=%zu wrapped=%d",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        matched_generic_lobby ? 1u : 0u,
        static_cast<unsigned long long>(request_job_id),
        has_request_job ? 1u : 0u,
        GBE_local_lobby.pass_key.size(),
        wrapped ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaInviteToLobbyRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    GBE_DotaInviteToLobbyRequest request{};
    if (!GBE_ParseDotaInviteToLobbyBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 4512 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    uint64 dota_lobby_id = GBE_local_lobby.lobby_id;
    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    if ((!GBE_local_lobby.active || dota_lobby_id == 0 || !generic_lobby_id.IsLobby()) && GBE_shared_dota_lobby_state.valid) {
        dota_lobby_id = GBE_shared_dota_lobby_state.lobby_id;
        generic_lobby_id = CSteamID((uint64)GBE_shared_dota_lobby_state.generic_lobby_id);
    }

    Steam_Client *steam_client = get_steam_client();
    bool sent_invite = false;
    bool sent_lobby_snapshot = false;
    if (steam_client && steam_client->steam_matchmaking && generic_lobby_id.IsLobby() && request.steam_id != 0) {
        sent_lobby_snapshot = steam_client->steam_matchmaking->SendLobbySnapshotToUserForDotaInvite(generic_lobby_id, CSteamID((uint64)request.steam_id));
        sent_invite = steam_client->steam_matchmaking->InviteUserToLobby(generic_lobby_id, CSteamID((uint64)request.steam_id));
    }

    bool sent_dota_invite = false;
    if (sent_invite && sent_lobby_snapshot && dota_lobby_id != 0)
        sent_dota_invite = true;

    std::string response_4502;
    if (!GBE_BuildDotaInvitationCreatedPayload(dota_lobby_id, request.steam_id, false, response_4502)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 4502 invite response dota_lobby_id=%llu", static_cast<unsigned long long>(dota_lobby_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 4512 dota_lobby_id=%llu", static_cast<unsigned long long>(dota_lobby_id));
            return true;
        }

        std::string wrapped_4502;
        if (!GBE_BuildWrappedDotaReplayMessage(response_4502, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_4502)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 4502 invite response dota_lobby_id=%llu", static_cast<unsigned long long>(dota_lobby_id));
            return true;
        }
        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_4502);
    } else {
        push_incoming_now(GBE_kGCInvitationCreated | GBE_kProtoMask, response_4502);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Processed 4512 invite dota_lobby_id=%llu generic_lobby_id=%llu invitee=%llu client_version=%u sent_invite=%u sent_lobby_snapshot=%u sent_dota_invite=%u wrapped=%d",
        static_cast<unsigned long long>(dota_lobby_id),
        static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
        static_cast<unsigned long long>(request.steam_id),
        request.has_client_version ? request.client_version : 0u,
        sent_invite ? 1u : 0u,
        sent_lobby_snapshot ? 1u : 0u,
        sent_dota_invite ? 1u : 0u,
        wrapped ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaLobbyInviteResponseRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    GBE_DotaLobbyInviteResponseRequest request{};
    if (!GBE_ParseDotaLobbyInviteResponseBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 4513 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    CSteamID matched_generic_lobby_id = k_steamIDNil;
    GBE_LocalLobby matched_lobby{};
    bool matched_generic_lobby = request.has_lobby_id && request.lobby_id != 0 &&
        GBE_FindDotaGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept");

    Steam_Client *steam_client = get_steam_client();
    if (!matched_generic_lobby && steam_client && steam_client->steam_matchmaking && request.has_lobby_id && request.lobby_id != 0) {
        matched_generic_lobby_id = steam_client->steam_matchmaking->FindLobbyByDotaLobbyIdForInvite(
            request.lobby_id,
            GBE_kDotaGenericLobbyMarkerKey,
            GBE_kDotaGenericLobbyMarkerValue,
            GBE_kDotaGenericLobbyDotaLobbyIdKey);
        if (matched_generic_lobby_id.IsLobby()) {
            steam_client->steam_matchmaking->JoinLobby(matched_generic_lobby_id);
            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
            matched_generic_lobby = GBE_FindDotaGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept_local_find");
        }
    }

    if (request.has_accept && !request.accept) {
        std::string response_remove_2011;
        if (request.has_lobby_id && request.lobby_id != 0 && GBE_BuildDotaRemoveLobbyInvitePayload(request.lobby_id, settings->get_local_steam_id().ConvertToUint64(), response_remove_2011)) {
            if (wrapped) {
                if (outer_session_field_raw) {
                    std::string wrapped_remove_2011;
                    if (GBE_BuildWrappedDotaReplayMessage(response_remove_2011, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_remove_2011))
                        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_remove_2011);
                }
            } else {
                push_incoming_now(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_remove_2011);
            }
        }

        std::string response_25;
        if (GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(4u, settings->get_local_steam_id().ConvertToUint64(), response_25)) {
            if (wrapped) {
                if (outer_session_field_raw) {
                    std::string wrapped_25;
                    if (GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_25))
                        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_25);
                }
            } else {
                push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
            }
        }

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Processed declined 4513 invite response lobby_id=%llu matched_generic=%u generic_lobby_id=%llu client_version=%u wrapped=%d",
            static_cast<unsigned long long>(request.lobby_id),
            matched_generic_lobby ? 1u : 0u,
            static_cast<unsigned long long>(matched_generic_lobby_id.ConvertToUint64()),
            request.has_client_version ? request.client_version : 0u,
            wrapped ? 1 : 0);
        return true;
    }

    std::string join_body;
    if (request.has_lobby_id)
        GBE_AppendProtoVarIntField(join_body, 1u, request.lobby_id);

    if (!GBE_HandleDotaPracticeLobbyJoinRequest(join_body, 0u, false, wrapped, outer_session_field_raw, false))
        return false;

    std::string response_remove_2011;
    if (request.has_lobby_id && request.lobby_id != 0 && GBE_BuildDotaRemoveLobbyInvitePayload(request.lobby_id, settings->get_local_steam_id().ConvertToUint64(), response_remove_2011)) {
        if (wrapped) {
            if (outer_session_field_raw) {
                std::string wrapped_remove_2011;
                if (GBE_BuildWrappedDotaReplayMessage(response_remove_2011, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_remove_2011))
                    push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_remove_2011);
            }
        } else {
            push_incoming_now(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_remove_2011);
        }
    }

    std::string response_25;
    if (GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(4u, settings->get_local_steam_id().ConvertToUint64(), response_25)) {
        if (wrapped) {
            if (outer_session_field_raw) {
                std::string wrapped_25;
                if (GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_25))
                    push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_25);
            }
        } else {
            push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
        }
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Processed 4513 invite response lobby_id=%llu accept=%u matched_generic=%u generic_lobby_id=%llu client_version=%u wrapped=%d",
        static_cast<unsigned long long>(request.lobby_id),
        (!request.has_accept || request.accept) ? 1u : 0u,
        matched_generic_lobby ? 1u : 0u,
        static_cast<unsigned long long>(matched_generic_lobby_id.ConvertToUint64()),
        request.has_client_version ? request.client_version : 0u,
        wrapped ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaJoinChatChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7009 because no local lobby is active");
        return true;
    }

    GBE_DotaJoinChatChannelRequest request{};
    if (!GBE_ParseDotaJoinChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7009 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_chat_channel = true;
    if (GBE_local_lobby.chat_channel_id == 0)
        GBE_local_lobby.chat_channel_id = GBE_GenerateDotaChatChannelId();
    GBE_local_lobby.chat_channel_name = request.channel_name;
    GBE_local_lobby.chat_channel_type = request.has_channel_type ? request.channel_type : 3u;

    if (GBE_local_lobby.generic_lobby_id != 0) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking)
            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
    }

    GBE_PublishSharedDotaLobbyState("7009_join_chat");

    GBE_LocalLobby lobby_snapshot{};
    if (!GBE_CaptureCurrentDotaLobbyState("7009_join_chat", lobby_snapshot))
        lobby_snapshot = GBE_local_lobby;

    std::string response_7010;
    if (!GBE_BuildDotaJoinChatChannelResponsePayload(
            settings->get_local_steam_id().ConvertToUint64(),
            lobby_snapshot.generic_lobby_id,
            lobby_snapshot.chat_channel_id,
            lobby_snapshot.chat_channel_name,
            std::string(settings->get_local_name()),
            lobby_snapshot.members,
            lobby_snapshot.owner_steam_id,
            lobby_snapshot.owner_name,
            lobby_snapshot.chat_channel_type,
            response_7010)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7010 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7010 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        std::string wrapped_7010;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7010, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7010)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7010 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7010);
    } else {
        push_incoming_now(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel joined. name=%s channel_id=%llu channel_type=%u members=%zu wrapped=%d",
        GBE_local_lobby.chat_channel_name.c_str(),
        static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
        GBE_local_lobby.chat_channel_type,
        lobby_snapshot.members.size(),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaChatMessageRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7273 because no local lobby is active");
        return true;
    }

    GBE_DotaChatMessageRequest request{};
    if (!GBE_ParseDotaChatMessageBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7273 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    const uint64 channel_id = request.has_channel_id ? request.channel_id : GBE_local_lobby.chat_channel_id;
    const uint32 account_id = request.has_account_id ? request.account_id : settings->get_local_steam_id().GetAccountID();
    const std::string persona_name = request.has_persona_name ? request.persona_name : std::string(settings->get_local_name());

    std::string chat_7273;
    if (!GBE_BuildDotaChatMessagePayload(request_body, request, channel_id, account_id, persona_name, chat_7273)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7273 chat payload channel_id=%llu", static_cast<unsigned long long>(channel_id));
        return true;
    }
    (void)wrapped;
    (void)outer_session_field_raw;

    if (network && GBE_local_lobby.generic_lobby_id != 0) {
        auto steam_message = new Steam_Messages();
        steam_message->set_type(Steam_Messages::FRIEND_CHAT);
        steam_message->set_message(chat_7273);

        Common_Message msg{};
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        msg.set_allocated_steam_messages(steam_message);
        network->sendToAll(&msg, true);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat message relayed. channel_id=%llu account_id=%u persona=%s text_size=%zu wrapped=%d local_echo=0",
        static_cast<unsigned long long>(channel_id),
        account_id,
        persona_name.c_str(),
        request.text.size(),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaFriendLobbyInviteMessage(Common_Message *msg)
{
    if (!msg || !msg->has_friend_messages() || !gc_initialized || gc_profile != GC_PROFILE_DOTA2)
        return false;

    if (msg->friend_messages().type() != Friend_Messages::LOBBY_INVITE)
        return false;

    CSteamID generic_lobby_id((uint64)msg->friend_messages().lobby_id());
    if (!generic_lobby_id.IsLobby())
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();

    const char *marker = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMarkerKey);
    if (!marker || std::strcmp(marker, GBE_kDotaGenericLobbyMarkerValue) != 0)
        return false;

    const uint64 dota_lobby_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyDotaLobbyIdKey));
    if (dota_lobby_id == 0) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring friend lobby invite without Dota lobby id generic_lobby_id=%llu source=%llu",
            static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
            static_cast<unsigned long long>(msg->source_id())
        );
        return true;
    }

    uint64 owner_steam_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey));
    if (owner_steam_id == 0)
        owner_steam_id = msg->source_id();
    const uint64 inviter_steam_id = msg->source_id() != 0 ? msg->source_id() : owner_steam_id;

    const char *owner_name_value = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
    const std::string owner_name = owner_name_value && owner_name_value[0] != '\0'
        ? std::string(owner_name_value)
        : std::string("Lobby Host");

    auto get_invite_member_name = [&](uint64 steam_id) -> std::string {
        CSteamID member_id((uint64)steam_id);
        const char *member_name = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberNameKey);
        if (member_name && member_name[0] != '\0')
            return std::string(member_name);
        if (steam_id == owner_steam_id || steam_id == inviter_steam_id)
            return owner_name;
        return std::string("Lobby Host");
    };

    std::vector<std::pair<uint64, std::string>> invite_members;
    const std::string inviter_name = get_invite_member_name(inviter_steam_id);
    if (inviter_steam_id != 0)
        invite_members.emplace_back(inviter_steam_id, inviter_name);
    for (const auto &member_id : steam_client->steam_matchmaking->GetLobbyMemberListSnapshot(generic_lobby_id)) {
        const uint64 member_steam_id = member_id.ConvertToUint64();
        if (member_steam_id == 0 || member_steam_id == inviter_steam_id)
            continue;
        invite_members.emplace_back(member_steam_id, get_invite_member_name(member_steam_id));
    }

    const char *room_name_value = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey);
    const std::string room_name = room_name_value && room_name_value[0] != '\0'
        ? std::string(room_name_value)
        : owner_name;

    std::string invite_24;
    if (!GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
            dota_lobby_id,
            inviter_steam_id,
            settings->get_local_steam_id().ConvertToUint64(),
            inviter_name,
            invite_members,
            invite_24)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed building 2011 from friend lobby invite dota_lobby_id=%llu generic_lobby_id=%llu source=%llu",
            static_cast<unsigned long long>(dota_lobby_id),
            static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
            static_cast<unsigned long long>(msg->source_id())
        );
        return true;
    }

    push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, invite_24);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Created 2011 lobby invite from friend invite dota_lobby_id=%llu generic_lobby_id=%llu source=%llu owner=%llu members=%zu room='%s'",
        static_cast<unsigned long long>(dota_lobby_id),
        static_cast<unsigned long long>(generic_lobby_id.ConvertToUint64()),
        static_cast<unsigned long long>(msg->source_id()),
        static_cast<unsigned long long>(owner_steam_id),
        invite_members.size(),
        room_name.c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaNetworkLobbyInviteMessage(Common_Message *msg)
{
    if (!msg || !msg->has_steam_messages() || !gc_initialized || gc_profile != GC_PROFILE_DOTA2)
        return false;

    if (msg->steam_messages().type() != Steam_Messages::FRIEND_CHAT)
        return false;

    const std::string &message = msg->steam_messages().message();
    if (!GBE_IsDotaLobbyInviteCacheSubscribedPayload(message))
        return false;

    push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, message);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Received network 2011 lobby invite source=%llu size=%zu",
        static_cast<unsigned long long>(msg->source_id()),
        message.size()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaNetworkChatMessage(Common_Message *msg)
{
    if (!msg || !msg->has_steam_messages() || !gc_initialized || gc_profile != GC_PROFILE_DOTA2)
        return false;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)
        return false;

    if (msg->steam_messages().type() != Steam_Messages::FRIEND_CHAT)
        return false;

    const std::string &message = msg->steam_messages().message();
    if (message.size() < 8u)
        return false;

    uint32 inner_emsg = 0;
    std::memcpy(&inner_emsg, message.data(), sizeof(inner_emsg));
    if (GBE_GC_MaskedEMsg(inner_emsg) != GBE_kDotaChatMessage)
        return false;

    const size_t body_offset = 8u;
    if (message.size() <= body_offset)
        return false;

    GBE_DotaChatMessageRequest request{};
    if (!GBE_ParseDotaChatMessageBody(
            reinterpret_cast<const uint8 *>(message.data() + body_offset),
            message.size() - body_offset,
            request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring malformed network 7273 chat source=%llu size=%zu",
            static_cast<unsigned long long>(msg->source_id()),
            message.size()
        );
        return true;
    }

    std::string local_channel_body;
    if (!GBE_RewriteProtoVarIntFields(
            message.substr(body_offset),
            { 2u },
            GBE_local_lobby.chat_channel_id,
            local_channel_body))
        return false;

    std::string sender_name;
    const uint64 sender_steam_id = msg->source_id();
    uint32 sender_account_id = request.has_account_id ? request.account_id : 0u;
    if (sender_account_id == 0u && sender_steam_id != 0ull)
        sender_account_id = CSteamID((uint64)sender_steam_id).GetAccountID();
    if (!request.has_persona_name) {
        if (sender_steam_id == settings->get_local_steam_id().ConvertToUint64()) {
            sender_name = std::string(settings->get_local_name());
        } else {
            Steam_Client *steam_client = get_steam_client();
            if (steam_client && steam_client->steam_matchmaking && GBE_local_lobby.generic_lobby_id != 0ull) {
                CSteamID generic_lobby((uint64)GBE_local_lobby.generic_lobby_id);
                CSteamID sender_id((uint64)sender_steam_id);
                if (generic_lobby.IsLobby() && sender_id.IsValid()) {
                    const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby, sender_id, GBE_kDotaGenericLobbyMemberNameKey);
                    if (generic_name && generic_name[0] != '\0')
                        sender_name = std::string(generic_name);
                }
            }

            for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
                if (!sender_name.empty())
                    break;
                if (member.steam_id != sender_steam_id && member.account_id != sender_account_id)
                    continue;

                CSteamID sender_id((uint64)(member.steam_id != 0ull ? member.steam_id : sender_steam_id));
                if (steam_client && steam_client->steam_friends) {
                    const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(sender_id);
                    if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                        sender_name = std::string(friend_name);
                }
                break;
            }
        }

        if (!sender_name.empty())
            GBE_AppendProtoBytesField(local_channel_body, 3u, sender_name);
    }

    std::string local_channel_message;
    if (!GBE_BuildDotaZeroHeaderPayload(GBE_kDotaChatMessage, local_channel_body, local_channel_message))
        return false;

    push_incoming_now(GBE_kDotaChatMessage | GBE_kProtoMask, local_channel_message);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Received network 7273 chat source=%llu size=%zu account_id=%u remote_channel=%llu local_channel=%llu text_size=%zu persona=%s",
        static_cast<unsigned long long>(msg->source_id()),
        message.size(),
        sender_account_id,
        static_cast<unsigned long long>(request.channel_id),
        static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
        request.text.size(),
        (request.has_persona_name ? request.persona_name : sender_name).c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaAbandonCurrentGameRequest(bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7035 because no local lobby is active");
        return true;
    }

    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    const uint32 lobby_state = GBE_local_lobby.state;
    const uint32 lobby_game_state = GBE_local_lobby.game_state;
    const bool treat_as_current_game_disconnect =
        is_server &&
        GBE_local_lobby.owner_connected &&
        lobby_state == 2u &&
        (GBE_local_lobby.server_id != 0 || lobby_game_state >= 1u);
    // Wrapped 7035 (user clicked Leave Game) can abandon at game_state >= 1
    // so players can leave during WAIT_FOR_PLAYERS_TO_LOAD if loading stalls.
    // Direct 7035 on a listen server (engine automatic state sync) requires
    // game_state >= 2 to avoid premature abandon during HERO_SELECTION.
    // Direct 7035 on a client (non-host) also uses game_state >= 1 because
    // the client has no engine-initiated 7035 -- it is always user-triggered.
    const uint32 abandon_game_state_threshold = (wrapped || !is_server) ? 1u : 2u;
    const bool ready_for_abandon_teardown =
        lobby_state == 2u &&
        lobby_game_state >= abandon_game_state_threshold;
    if (!ready_for_abandon_teardown) {
        if (treat_as_current_game_disconnect) {
            std::string response_25;
            if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 payload for current-game 7035 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
                return true;
            }

            GBE_pending_reset_after_cache_unsubscribed = true;
            GBE_pending_reset_after_cache_unsubscribed_lobby_id = lobby_id;
            GBE_MarkDotaAbandonedLobbySuppressed(lobby_id, "7035_current_game_disconnect");
            push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);

            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Treated 7035 as current-game disconnect. queued 25 and deferred reset until retrieval LobbyID=%llu state=%u game_state=%u owner_connected=%u",
                static_cast<unsigned long long>(lobby_id),
                lobby_state,
                lobby_game_state,
                GBE_local_lobby.owner_connected ? 1u : 0u
            );
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring early 7035 before launch reaches a current-game stage LobbyID=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            static_cast<unsigned long long>(lobby_id),
            lobby_state,
            lobby_game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
        return true;
    }

    if (wrapped && !outer_session_field_raw) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7035 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    GBE_DiscardQueuedDotaLaunchMessagesForAbandon("7035_ready_for_abandon_teardown");
    GBE_MarkDotaAbandonedLobbySuppressed(lobby_id, "7035_ready_for_abandon_teardown");

    if (!GBE_QueueDotaPostGameTeardown("7035_abandon_current_game", wrapped, outer_session_field_raw, true, true, true))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Processed 7035. sent 25 and postgame 7010 wrapped=%d LobbyID=%llu",
        wrapped ? 1 : 0,
        static_cast<unsigned long long>(lobby_id)
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_QueueDotaPostGameTeardown(const char *reason, bool wrapped, const std::string *outer_session_field_raw, bool suppress_previous_chat_channel, bool push_cache_unsubscribed, bool push_postgame_join)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring postgame teardown because no local lobby is active reason=%s", reason ? reason : "unknown");
        return true;
    }

    if (wrapped && !outer_session_field_raw) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for postgame teardown reason=%s LobbyID=%llu", reason ? reason : "unknown", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return false;
    }

    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    const uint64 pre_postgame_chat_channel_id = suppress_previous_chat_channel ? GBE_local_lobby.chat_channel_id : 0u;

    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 payload for postgame teardown LobbyID=%llu reason=%s", static_cast<unsigned long long>(lobby_id), reason ? reason : "unknown");
        return false;
    }

    GBE_ResetDotaPracticeLobbyLaunchPeripheralState();

    GBE_local_lobby.state = 3u;
    GBE_local_lobby.game_state = 6u;
    GBE_local_lobby.has_chat_channel = true;
    GBE_local_lobby.chat_channel_id = GBE_GenerateDotaPostGameChatChannelId();
    GBE_local_lobby.chat_channel_name = "PostGame_" + std::to_string(lobby_id);
    GBE_local_lobby.chat_channel_type = 18u;
    GBE_local_lobby.abandon_pre_postgame_chat_channel_id = pre_postgame_chat_channel_id;
    GBE_local_lobby.has_cache_version = false;
    GBE_local_lobby.cache_version = 0;
    GBE_local_lobby.has_cache_service_id = false;
    GBE_local_lobby.cache_service_id = 0;
    GBE_local_lobby.cache_service_list.clear();
    GBE_local_lobby.has_cache_sync_version = false;
    GBE_local_lobby.cache_sync_version = 0;
    GBE_local_lobby.abandon_postgame_active = true;
    GBE_PublishSharedDotaLobbyState(reason ? reason : "postgame_teardown");

    std::string response_7010_postgame;
    if (!GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
            steam_id,
            GBE_local_lobby.chat_channel_id,
            GBE_local_lobby.chat_channel_name,
            std::string(settings->get_local_name()),
            response_7010_postgame)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed building postgame 7010 payload LobbyID=%llu channel=%llu reason=%s",
            static_cast<unsigned long long>(lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
            reason ? reason : "unknown"
        );
        return false;
    }

    auto push_reply = [&](const std::string &payload, uint32 direct_emsg, const char *label) -> bool {
        if (wrapped) {
            std::string wrapped_message;
            if (!GBE_BuildWrappedDotaReplayMessage(payload, *outer_session_field_raw, steam_id, wrapped_message)) {
                GBE_GC_DebugLog(
                    "GC_DOTA_LOBBY",
                    "[LOBBY] Failed wrapping %s payload for postgame teardown LobbyID=%llu reason=%s",
                    label,
                    static_cast<unsigned long long>(lobby_id),
                    reason ? reason : "unknown"
                );
                return false;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_message);
            return true;
        }

        push_incoming_now(direct_emsg | GBE_kProtoMask, payload);
        return true;
    };

    if (push_cache_unsubscribed && !push_reply(response_25, GBE_kDotaCacheUnsubscribed, "25"))
        return false;

    if (push_postgame_join && !push_reply(response_7010_postgame, GBE_kDotaJoinChatChannelResponse, "7010_postgame"))
        return false;

    GBE_pending_reset_after_cache_unsubscribed = false;
    GBE_pending_reset_after_cache_unsubscribed_lobby_id = lobby_id;
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Queued postgame teardown cache_unsub=%u postgame_join=%u; deferring reset until 7272/7014 LobbyID=%llu pre_channel=%llu post_channel=%llu reason=%s",
        push_cache_unsubscribed ? 1u : 0u,
        push_postgame_join ? 1u : 0u,
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(pre_postgame_chat_channel_id),
        static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
        reason ? reason : "unknown"
    );

    GBE_UpdateDotaPracticeLobbyLaunchRichPresence("#DOTA_RP_PRIVATE_LOBBY", "RUN", true, false);

    std::string no_lobby_persona;
    if (GBE_BuildDotaPersonaStatePeripheralMessage(GBE_kDotaAbandonPersonaStatePrivateLobbyNoLobbyHex, steam_id, lobby_id, no_lobby_persona)) {
        // Rich Presence is already updated via ISteamFriends::SetRichPresence above.
        // No need to push 766 (CMsgClientPersonaState) into GC queue -- Dota ignores it.
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "built postgame persona label=private_lobby_no_lobby lobby_id=%llu size=%zu reason=%s (not queued, using SetRichPresence)",
            static_cast<unsigned long long>(lobby_id),
            no_lobby_persona.size(),
            reason ? reason : "unknown"
        );
    } else {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building postgame persona label=private_lobby_no_lobby lobby_id=%llu reason=%s",
            static_cast<unsigned long long>(lobby_id),
            reason ? reason : "unknown"
        );
    }

    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaGameMatchSignOutRequest(bool wrapped, const std::string *outer_session_field_raw, bool has_request_job, uint64 request_job_id)
{
    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    const uint64 match_id = GBE_local_lobby.match_id;
    const uint32 game_start_time = GBE_local_lobby.game_start_time;
    const uint32 duration = game_start_time != 0u ? static_cast<uint32>(std::time(nullptr)) - game_start_time : 0u;

    std::string response_7005;
    if (!GBE_BuildDotaGameMatchSignOutResponsePayload(match_id, duration, has_request_job, request_job_id, response_7005)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7005 signout response request_job=%llu has_job=%d", static_cast<unsigned long long>(request_job_id), has_request_job ? 1 : 0);
        return true;
    }

    if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
        if (GBE_local_lobby.game_state < 6u)
            GBE_local_lobby.game_state = 6u;
        if (GBE_local_lobby.state < 2u)
            GBE_local_lobby.state = 2u;
        GBE_PublishSharedDotaLobbyState("7004_signout_post_game");
        GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7004_signout_run_post_game");
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7004 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }

        std::string wrapped_7005;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7005, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7005)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7005 signout response LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7005);
    } else {
        push_incoming_now(GBE_kDotaGameMatchSignOutResponse | GBE_kProtoMask, response_7005);
    }

    if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
        GBE_QueueDotaPostGameTeardown("7004_signout_postgame", wrapped, outer_session_field_raw, false, false, false);
        GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7004_signout_postgame_state");

        std::string response_25;
        if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
            if (wrapped) {
                if (!outer_session_field_raw) {
                    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 25 after 7004 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
                } else {
                    std::string wrapped_25;
                    if (GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_25)) {
                        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_25);
                    } else {
                        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 25 after 7004 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
                    }
                }
            } else {
                push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
            }
            GBE_pending_dota_normal_signout_finalize_after_25 = true;
            GBE_pending_dota_normal_signout_finalize_lobby_id = lobby_id;
        } else {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 after 7004 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
        }
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Processed 7004 signout. replied 7005 and queued postgame teardown wrapped=%d LobbyID=%llu match_id=%llu request_job=%llu has_job=%d",
        wrapped ? 1 : 0,
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(match_id),
        static_cast<unsigned long long>(request_job_id),
        has_request_job ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyLeaveRequest(bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7040 because no local lobby is active");
        return true;
    }

    if (GBE_local_lobby.state == 2u) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring stale 7040 during active runtime lobby LobbyID=%llu state=%u game_state=%u match_id=%llu server_id=%llu wrapped=%d",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id),
            wrapped ? 1 : 0
        );
        return true;
    }

    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 payload for 7040 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
        return true;
    }

    std::string outbound_message;
    uint32 outbound_emsg = GBE_kDotaCacheUnsubscribed;

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7040 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }

        if (!GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), outbound_message)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 25 payload for 7040 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }
        outbound_emsg = GBE_kEMsgClientFromGC;
    } else {
        outbound_message = response_25;
    }

    push_incoming_now(outbound_emsg | GBE_kProtoMask, outbound_message);
    ResetGCMemory("7040_leave", true, false);

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Lobby leave requested. sent 25 and left generic lobby LobbyID=%llu wrapped=%d",
        static_cast<unsigned long long>(lobby_id),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyLaunchRequest(bool wrapped, const std::string *outer_session_field_raw, bool has_request_job, uint64 request_job_id)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7041 because no local lobby is active");
        return true;
    }

    if (wrapped && !outer_session_field_raw) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7041 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    GBE_ResetDotaPracticeLobbyLaunchPeripheralState();

    GBE_local_lobby.match_id = GBE_GenerateDotaMatchId();
    GBE_local_lobby.server_id = GBE_BuildDotaPracticeLobbyIpServerId(network ? network->getOwnIP() : 0u);
    {
        const std::string launch_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(network ? network->getOwnIP() : 0);
        if (GBE_ShouldPreferDotaLobbyConnectUpdate(GBE_local_lobby.connect, launch_connect))
            GBE_local_lobby.connect = launch_connect;
    }
    GBE_local_lobby.game_start_time = static_cast<uint32>(std::time(nullptr));
    GBE_local_lobby.launch_phase = GBE_kDotaLaunchPhaseRequested;
    GBE_PublishSharedDotaLobbyState("7041_launch_init");

    std::string stage1_message;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(GBE_local_lobby, GBE_local_lobby.owner_name, stage1_message, true)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed building initial 26 after 7041 LobbyID=%llu match_id=%llu server_id=%llu connect=%s",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id),
            GBE_local_lobby.connect.c_str()
        );
        return true;
    }

    if (wrapped) {
        std::string wrapped_message;
        if (!GBE_BuildWrappedDotaReplayMessage(stage1_message, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_message)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping initial 26 after 7041 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }
        stage1_message.swap(wrapped_message);
    }

    push_incoming_now(
        (wrapped ? GBE_kEMsgClientFromGC : GBE_kDotaPracticeLobbyDetailsUpdate) | GBE_kProtoMask,
        stage1_message,
        true,
        1u,
        0u
    );

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Sent initial 26 after 7041 path=%s has_request_job=%d request_job=%llu LobbyID=%llu match_id=%llu server_id=%llu game_start=%u connect=%s size=%zu body_prefix=%s",
        wrapped ? "wrapped" : "direct",
        has_request_job ? 1 : 0,
        static_cast<unsigned long long>(request_job_id),
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        GBE_local_lobby.game_start_time,
        GBE_local_lobby.connect.c_str(),
        stage1_message.size(),
        GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(stage1_message.data()), stage1_message.size(), 32).c_str()
    );

    GBE_UpdateDotaPracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false);
    GBE_MaybeQueueDotaPracticeLobbyLaunchPersonaState("#DOTA_RP_INIT", "SERVERSETUP", false, true, "7041_launch_init");

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Deferring remaining 7041 launch follow-ups until server_id sync LobbyID=%llu match_id=%llu server_id=%llu",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        static_cast<unsigned long long>(GBE_local_lobby.server_id)
    );

    return true;
}

bool Steam_Game_Coordinator::GBE_SendDotaPracticeLobbyDetailsUpdate(bool wrapped, const std::string *outer_session_field_raw, const char *reason)
{
    GBE_LocalLobby lobby{};
    if (!GBE_CaptureCurrentDotaLobbyState(reason ? reason : "details_update", lobby))
        return false;

    std::string response_26;
    if (!GBE_BuildAuthoritativeDotaPracticeLobbyDetailsUpdate(lobby, GBE_GetDotaLobbyOwnerName(), response_26)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 26 details update for LobbyID=%llu reason=%s", static_cast<unsigned long long>(lobby.lobby_id), reason ? reason : "unknown");
        return false;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 26 LobbyID=%llu reason=%s", static_cast<unsigned long long>(lobby.lobby_id), reason ? reason : "unknown");
            return false;
        }

        std::string wrapped_26;
        if (!GBE_BuildWrappedDotaReplayMessage(response_26, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_26)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 26 details update for LobbyID=%llu reason=%s", static_cast<unsigned long long>(lobby.lobby_id), reason ? reason : "unknown");
            return false;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_26);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent wrapped 26 details update LobbyID=%llu reason=%s size=%zu body_prefix=%s packet_prefix=%s",
            static_cast<unsigned long long>(lobby.lobby_id),
            reason ? reason : "unknown",
            wrapped_26.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_26.data()), response_26.size(), 32).c_str(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(wrapped_26.data()), wrapped_26.size(), 32).c_str()
        );
    } else {
        push_incoming_now(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_26);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Sent direct 26 details update LobbyID=%llu reason=%s size=%zu body_prefix=%s",
            static_cast<unsigned long long>(lobby.lobby_id),
            reason ? reason : "unknown",
            response_26.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_26.data()), response_26.size(), 32).c_str()
        );
    }

    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbySetDetailsRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7046 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyDetailsRequest request{};
    if (!GBE_ParseDotaPracticeLobbySetDetailsBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7046 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    if (request.has_lobby_id && request.lobby_id != GBE_local_lobby.lobby_id) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] 7046 LobbyID mismatch request=%llu local=%llu, keeping local state",
            static_cast<unsigned long long>(request.lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
    }

    if (request.has_room_name)
        GBE_local_lobby.room_name = request.room_name;
    if (request.has_server_region)
        GBE_local_lobby.server_region = request.server_region;
    if (request.has_lan)
        GBE_local_lobby.lan = request.lan;
    if (request.has_lan_host_ping_location)
        GBE_local_lobby.lan_host_ping_location = request.lan_host_ping_location;
    if (request.has_game_mode)
        GBE_local_lobby.game_mode = request.game_mode;
    if (request.has_bot_difficulty_radiant)
        GBE_local_lobby.bot_difficulty_radiant = request.bot_difficulty_radiant;
    if (request.has_allow_cheats)
        GBE_local_lobby.allow_cheats = request.allow_cheats;
    if (request.has_fill_with_bots)
        GBE_local_lobby.fill_with_bots = request.fill_with_bots;
    if (request.has_allow_spectating)
        GBE_local_lobby.allow_spectating = request.allow_spectating;
    if (request.has_pass_key)
        GBE_local_lobby.pass_key = request.pass_key;
    if (request.has_visibility)
        GBE_local_lobby.visibility = request.visibility;
    if (request.has_bot_difficulty_dire)
        GBE_local_lobby.bot_difficulty_dire = request.bot_difficulty_dire;
    if (request.has_bot_radiant)
        GBE_local_lobby.bot_radiant = request.bot_radiant;
    if (request.has_bot_dire)
        GBE_local_lobby.bot_dire = request.bot_dire;
    GBE_PublishSharedDotaLobbyState("7046_set_details");
    GBE_PublishDotaPracticeLobbyMetadata("7046_set_details");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7046"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Room details updated. mode=%u server_region=%u lan=%u lan_ping=%s cheats=%u bots=%u spectating=%u visibility=%u bot_diff_r=%u bot_diff_d=%u bot_radiant=%llu bot_dire=%llu name=%s password_len=%zu",
        GBE_local_lobby.game_mode,
        GBE_local_lobby.server_region,
        GBE_local_lobby.lan ? 1u : 0u,
        GBE_local_lobby.lan_host_ping_location.c_str(),
        GBE_local_lobby.allow_cheats ? 1u : 0u,
        GBE_local_lobby.fill_with_bots ? 1u : 0u,
        GBE_local_lobby.allow_spectating ? 1u : 0u,
        GBE_local_lobby.visibility,
        GBE_local_lobby.bot_difficulty_radiant,
        GBE_local_lobby.bot_difficulty_dire,
        static_cast<unsigned long long>(GBE_local_lobby.bot_radiant),
        static_cast<unsigned long long>(GBE_local_lobby.bot_dire),
        GBE_local_lobby.room_name.c_str(),
        GBE_local_lobby.pass_key.size()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbySetTeamSlotRequest(const std::string &request_body, uint64 request_job_id, bool has_request_job, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7047 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbySetTeamSlotRequest request{};
    if (!GBE_ParseDotaPracticeLobbySetTeamSlotBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7047 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();
    const bool local_is_owner = local_steam_id != 0ull && local_steam_id == GBE_local_lobby.owner_steam_id;
    if (local_is_owner) {
        if (request.has_team)
            GBE_local_lobby.owner_team = request.team;
        if (request.has_slot)
            GBE_local_lobby.owner_slot = request.slot;
    }
    bool updated_local_member = false;
    for (GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        if (member.steam_id != local_steam_id)
            continue;
        if (request.has_team)
            member.team = request.team;
        if (request.has_slot)
            member.slot = request.slot;
        updated_local_member = true;
        break;
    }
    if (!updated_local_member) {
        GBE_DotaLobbyMemberState member{};
        member.steam_id = local_steam_id;
        member.account_id = settings->get_local_steam_id().GetAccountID();
        member.team = request.has_team ? request.team : GBE_kDotaTeamPlayerPool;
        member.slot = request.has_slot ? request.slot : 0u;
        member.connected = GBE_local_lobby.state == 3u;
        GBE_UpsertDotaLobbyMember(GBE_local_lobby.members, member);
    }
    if (request.has_bot_difficulty) {
        const uint32 bot_team = request.has_team ? request.team : GBE_local_lobby.owner_team;
        if (GBE_IsDotaDireTeam(bot_team))
            GBE_local_lobby.bot_difficulty_dire = request.bot_difficulty;
        else
            GBE_local_lobby.bot_difficulty_radiant = request.bot_difficulty;
    }
    GBE_PublishDotaPracticeLobbyLocalMemberData("7047_set_team_slot");
    GBE_PublishSharedDotaLobbyState("7047_set_team_slot");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7047"))
        return true;

    if (has_request_job) {
        std::string response_7055;
        if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for 7047 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        if (wrapped) {
            if (!outer_session_field_raw) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7047 7055 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            std::string wrapped_7055;
            if (!GBE_BuildWrappedDotaReplayMessage(response_7055, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7055)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7055 payload for 7047 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7055);
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Sent wrapped 7055 ack for 7047 LobbyID=%llu request_job=%llu size=%zu body_prefix=%s packet_prefix=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(request_job_id),
                wrapped_7055.size(),
                GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_7055.data()), response_7055.size(), 32).c_str(),
                GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(wrapped_7055.data()), wrapped_7055.size(), 32).c_str()
            );
        } else {
            push_incoming_now(GBE_kDotaPracticeLobbyResponse | GBE_kProtoMask, response_7055);
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Sent direct 7055 ack for 7047 LobbyID=%llu request_job=%llu size=%zu body_prefix=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                static_cast<unsigned long long>(request_job_id),
                response_7055.size(),
                GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(response_7055.data()), response_7055.size(), 32).c_str()
            );
        }
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Team slot updated. local_team=%u local_slot=%u owner_team=%u owner_slot=%u bot_diff_req=%u has_bot_diff=%d",
        request.has_team ? request.team : 0u,
        request.has_slot ? request.slot : 0u,
        GBE_local_lobby.owner_team,
        GBE_local_lobby.owner_slot,
        request.bot_difficulty,
        request.has_bot_difficulty ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyKickRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.generic_lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7081 because no local lobby is active");
        return true;
    }

    const uint64 local_steam_id = settings->get_local_steam_id().ConvertToUint64();
    if (local_steam_id != GBE_local_lobby.owner_steam_id) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7081 because local user is not Dota lobby owner LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    GBE_DotaPracticeLobbyKickRequest request{};
    if (!GBE_ParseDotaPracticeLobbyKickBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7081 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    if (request.account_id == 0u || request.account_id == settings->get_local_steam_id().GetAccountID()) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7081 invalid target account_id=%u LobbyID=%llu", request.account_id, static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    uint64 kicked_steam_id = 0ull;
    for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
        if (member.steam_id != 0ull && member_account_id == request.account_id) {
            kicked_steam_id = member.steam_id;
            break;
        }
    }

    if (kicked_steam_id == 0ull) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7081 because target account_id=%u is not in Dota lobby LobbyID=%llu", request.account_id, static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7081 because matchmaking is unavailable LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    GBE_LocalLobby before_lobby = GBE_local_lobby;
    for (GBE_DotaLobbyMemberState &member : before_lobby.members) {
        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
        if (member.steam_id != 0ull && member_account_id == request.account_id) {
            member = GBE_DotaLobbyMemberState{};
            break;
        }
    }

    CSteamID generic_lobby_id((uint64)GBE_local_lobby.generic_lobby_id);
    const bool kicked = steam_client->steam_matchmaking->KickLobbyMemberForDota(generic_lobby_id, CSteamID((uint64)kicked_steam_id));
    if (!kicked) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed kicking generic lobby member for 7081 LobbyID=%llu generic_lobby_id=%llu target_account=%u target_steam=%llu",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
            request.account_id,
            static_cast<unsigned long long>(kicked_steam_id)
        );
        return true;
    }

    GBE_local_lobby = before_lobby;
    GBE_PublishSharedDotaLobbyState("7081_kick_member");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7081"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Kicked practice lobby member target_account=%u target_steam=%llu LobbyID=%llu generic_lobby_id=%llu wrapped=%d",
        request.account_id,
        static_cast<unsigned long long>(kicked_steam_id),
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.generic_lobby_id),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaLeaveChatChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    GBE_DotaLeaveChatChannelRequest request{};
    if (!GBE_ParseDotaLeaveChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7272 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    const uint64 local_channel_id = GBE_local_lobby.chat_channel_id;
    const uint64 channel_id = request.channel_id != 0 ? request.channel_id : local_channel_id;
    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    const uint64 pre_postgame_channel_id = GBE_local_lobby.abandon_pre_postgame_chat_channel_id;
    const bool leaving_postgame_channel =
        GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.has_chat_channel &&
        local_channel_id != 0 &&
        GBE_local_lobby.chat_channel_type == 18u;
    const bool matches_current_postgame_channel = channel_id == local_channel_id;
    const bool matches_pre_postgame_channel = pre_postgame_channel_id != 0 && channel_id == pre_postgame_channel_id;
    if (!GBE_local_lobby.active || !GBE_local_lobby.has_chat_channel) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Replying 7014 for stale 7272 after lobby reset without restoring lobby state. request_channel=%llu active=%u has_chat=%u local_channel=%llu",
            static_cast<unsigned long long>(channel_id),
            GBE_local_lobby.active ? 1u : 0u,
            GBE_local_lobby.has_chat_channel ? 1u : 0u,
            static_cast<unsigned long long>(local_channel_id)
        );

        if (channel_id == 0) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring stale 7272 after lobby reset because no request channel is available");
            return true;
        }

        std::string stale_response_7014;
        if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, settings->get_local_steam_id().ConvertToUint64(), stale_response_7014)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building stale 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        if (wrapped) {
            if (!outer_session_field_raw) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for stale 7272 channel=%llu", static_cast<unsigned long long>(channel_id));
                return true;
            }

            std::string wrapped_stale_7014;
            if (!GBE_BuildWrappedDotaReplayMessage(stale_response_7014, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_stale_7014)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping stale 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
                return true;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_stale_7014);
        } else {
            push_incoming_now(GBE_kDotaOtherLeftChannel | GBE_kProtoMask, stale_response_7014);
        }

        return true;
    }
    if (channel_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7272 because no chat channel is active");
        return true;
    }

    const bool leaving_non_current_channel_during_abandon =
        leaving_postgame_channel &&
        !matches_current_postgame_channel &&
        matches_pre_postgame_channel;
    const bool leaving_legacy_channel_after_signout =
        leaving_postgame_channel &&
        !matches_current_postgame_channel &&
        pre_postgame_channel_id == 0;
    if (leaving_legacy_channel_after_signout) {
        std::string response_7010_postgame;
        if (GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
                steam_id,
                local_channel_id,
                GBE_local_lobby.chat_channel_name,
                std::string(settings->get_local_name()),
                response_7010_postgame)) {
            if (wrapped) {
                if (!outer_session_field_raw) {
                    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
                    return true;
                }

                std::string wrapped_7010_postgame;
                if (GBE_BuildWrappedDotaReplayMessage(response_7010_postgame, *outer_session_field_raw, steam_id, wrapped_7010_postgame)) {
                    push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7010_postgame);
                } else {
                    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
                }
            } else {
                push_incoming_now(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010_postgame);
            }
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Queued postgame 7010 after normal signout legacy 7272 request_channel=%llu post_channel=%llu lobby_id=%llu",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(lobby_id)
            );
        } else {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
        }
    }
    if (leaving_non_current_channel_during_abandon) {
        GBE_pending_dota_abandon_finalize_after_7014 = true;
        GBE_pending_dota_abandon_finalize_lobby_id = lobby_id;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Handling pre-postgame 7272 during abandon teardown (replying 7014, reset after retrieval). request_channel=%llu current_postgame_channel=%llu pre_postgame_channel=%llu matched_pre=%u lobby_id=%llu",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(local_channel_id),
            static_cast<unsigned long long>(GBE_local_lobby.abandon_pre_postgame_chat_channel_id),
            matches_pre_postgame_channel ? 1u : 0u,
            static_cast<unsigned long long>(lobby_id)
        );
    }

    std::string response_7014;
    if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, settings->get_local_steam_id().ConvertToUint64(), response_7014)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7272 channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        std::string wrapped_7014;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7014, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7014)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7014);
    } else {
        push_incoming_now(GBE_kDotaOtherLeftChannel | GBE_kProtoMask, response_7014);
    }

    if (leaving_postgame_channel) {
        if (!matches_current_postgame_channel) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Handled non-current 7272 during postgame teardown. request_channel=%llu local_channel=%llu pre_postgame_channel=%llu",
                static_cast<unsigned long long>(request.channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(pre_postgame_channel_id)
            );
            return true;
        }

        GBE_UpdateDotaPracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);

        // During host disconnect from hero selection, the real client can still be unwinding
        // server/game-rules state after postgame chat leaves. Clearing the entire local/generic
        // lobby snapshot here is too early and can race later disconnect teardown.
        GBE_local_lobby.has_chat_channel = false;
        GBE_local_lobby.chat_channel_id = 0;
        GBE_local_lobby.chat_channel_name.clear();
        GBE_local_lobby.chat_channel_type = 0;
        GBE_local_lobby.abandon_pre_postgame_chat_channel_id = 0;

        std::string persona_message;
        if (!GBE_BuildDotaPersonaStatePeripheralMessage(GBE_kDotaAbandonPersonaStateInitHex, steam_id, lobby_id, persona_message)) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "failed building abandon persona label=7272_init lobby_id=%llu",
                static_cast<unsigned long long>(lobby_id)
            );
        } else {
            // Rich Presence already handled via ISteamFriends::SetRichPresence.
            // Do not push 766 into GC queue -- Dota does not handle it.
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "built abandon persona label=7272_init lobby_id=%llu size=%zu (not queued, using SetRichPresence)",
                static_cast<unsigned long long>(lobby_id),
                persona_message.size()
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Deferred full lobby reset after postgame 7272 to avoid racing disconnect teardown LobbyID=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    } else {
        // Only clear chat state if the request channel matches the current local channel.
        // A stale 7272 from a previous game's PostGame channel should not wipe the current
        // lobby's chat state -- doing so causes the next abandon to lose pre_channel context,
        // which prevents the postgame 7272/7014 from triggering ResetGCMemory and the
        // client never sees the score screen.
        const bool request_matches_local = (channel_id == local_channel_id);
        if (request_matches_local) {
            GBE_local_lobby.has_chat_channel = false;
            GBE_local_lobby.chat_channel_id = 0;
            GBE_local_lobby.chat_channel_name.clear();
            GBE_local_lobby.chat_channel_type = 0;
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Ignoring stale 7272 for non-current channel; preserving current chat state. request_channel=%llu local_channel=%llu lobby_id=%llu state=%u game_state=%u",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state
            );
            return true;
        }
    }

    // If shared state was already cleared by the normal signout finalize (GBE_FinalizeDotaNormalSignoutAfterCacheUnsubscribed),
    // do not re-publish stale local lobby state back into it. Instead, leave the generic lobby and clear local state.
    if (leaving_postgame_channel && matches_current_postgame_channel && !GBE_shared_dota_lobby_state.valid) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Skipping publish after postgame 7272 because shared state was already cleared by signout finalize LobbyID=%llu",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        // Leave the generic lobby so other members see the lobby destroyed and can clean up.
        GBE_LeaveGenericLobby();
        GBE_local_lobby = GBE_LocalLobby{};
    } else {
        GBE_PublishSharedDotaLobbyState("7272_leave_chat");
    }
    if (!GBE_MaybeHandleDotaPracticeLobbyKicked("7272_leave_chat")) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Chat channel left. channel=%llu wrapped=%d",
            static_cast<unsigned long long>(channel_id),
            wrapped ? 1 : 0
        );
        return true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel left. channel=%llu wrapped=%d",
        static_cast<unsigned long long>(channel_id),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyJoinBroadcastChannelRequest(const std::string &request_body, uint64 request_job_id, bool has_request_job, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7149 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7149 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = true;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    GBE_local_lobby.broadcast_country_code = request.has_country_code ? request.country_code : std::string();
    GBE_local_lobby.broadcast_description = request.has_description ? request.description : std::string();
    GBE_local_lobby.broadcast_language_code = request.has_language_code ? request.language_code : std::string();
    GBE_PublishSharedDotaLobbyState("7149_join_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7149"))
        return true;

    if (has_request_job) {
        std::string response_7055;
        if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for 7149 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        if (wrapped) {
            if (!outer_session_field_raw) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7149 7055 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            std::string wrapped_7055;
            if (!GBE_BuildWrappedDotaReplayMessage(response_7055, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7055)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7055 payload for 7149 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7055);
        } else {
            push_incoming_now(GBE_kDotaPracticeLobbyResponse | GBE_kProtoMask, response_7055);
        }
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel joined. channel=%u country=%s description=%s language=%s",
        GBE_local_lobby.broadcast_channel_id,
        GBE_local_lobby.broadcast_country_code.c_str(),
        GBE_local_lobby.broadcast_description.c_str(),
        GBE_local_lobby.broadcast_language_code.c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaLobbyUpdateBroadcastChannelInfoRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7367 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7367 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = true;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    if (request.has_country_code)
        GBE_local_lobby.broadcast_country_code = request.country_code;
    if (request.has_description)
        GBE_local_lobby.broadcast_description = request.description;
    if (request.has_language_code)
        GBE_local_lobby.broadcast_language_code = request.language_code;
    GBE_PublishSharedDotaLobbyState("7367_update_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7367"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel info updated. channel=%u country=%s description=%s language=%s",
        GBE_local_lobby.broadcast_channel_id,
        GBE_local_lobby.broadcast_country_code.c_str(),
        GBE_local_lobby.broadcast_description.c_str(),
        GBE_local_lobby.broadcast_language_code.c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyCloseBroadcastChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 8054 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 8054 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = false;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    GBE_local_lobby.broadcast_country_code.clear();
    GBE_local_lobby.broadcast_description.clear();
    GBE_local_lobby.broadcast_language_code.clear();
    GBE_PublishSharedDotaLobbyState("8054_close_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "8054"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel closed. channel=%u",
        request.channel
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaDestroyLobbyRequest(uint64 request_job_id, bool has_request_job, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 8246 because no local lobby is active");
        return true;
    }

    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 25 payload for 8246 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
        return true;
    }

    std::string outbound_25 = response_25;
    uint32 outbound_25_emsg = GBE_kDotaCacheUnsubscribed;

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 8246 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }

        if (!GBE_BuildWrappedDotaReplayMessage(response_25, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), outbound_25)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 25 payload for 8246 LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }
        outbound_25_emsg = GBE_kEMsgClientFromGC;
    }

    std::string outbound_8247;
    uint32 outbound_8247_emsg = wrapped ? GBE_kEMsgClientFromGC : GBE_kDotaDestroyLobbyResponse;
    if (has_request_job) {
        std::string response_8247;
        if (!GBE_BuildDotaDestroyLobbyResponsePayload(request_job_id, response_8247)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 8247 payload for LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
            return true;
        }

        if (wrapped) {
            if (!GBE_BuildWrappedDotaReplayMessage(response_8247, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), outbound_8247)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 8247 payload for LobbyID=%llu", static_cast<unsigned long long>(lobby_id));
                return true;
            }
        } else {
            outbound_8247 = response_8247;
        }
    }

    ResetGCMemory("8246_destroy", true, true);
    push_incoming_now(outbound_25_emsg | GBE_kProtoMask, outbound_25);
    if (has_request_job)
        push_incoming_now(outbound_8247_emsg | GBE_kProtoMask, outbound_8247);

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Lobby destroyed. unsubscribed LobbyID=%llu wrapped=%d request_job=%llu has_job=%d",
        static_cast<unsigned long long>(lobby_id),
        wrapped ? 1 : 0,
        static_cast<unsigned long long>(request_job_id),
        has_request_job ? 1 : 0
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

bool Steam_Game_Coordinator::GBE_SendDotaGcPacket(
    const gbe::gc::GcDeliveryContext &delivery,
    uint32 inner_emsg,
    const std::string &inner_payload)
{
    uint32 wire_msg_type = 0;
    std::string wire_payload;
    if (!gbe::gc::WrapOutboundGcPayload(delivery, inner_emsg, inner_payload, wire_msg_type, wire_payload)) {
        GBE_GC_DebugLog("GC_DOTA_WIRE", "failed wrapping outbound emsg=%u wrapped=%d", inner_emsg, delivery.wrapped ? 1 : 0);
        return false;
    }
    push_incoming_now(wire_msg_type, wire_payload);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaFindTopSourceTVGamesRequest(
    const gbe::gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    gamecoordinator::dota::CMsgGCToClientFindTopSourceTVGamesResponse resp_proto;
    bool found_game = false;

    auto append_game_entry = [&](uint32 start_time, uint64 srv_id, uint64 lob_id, uint32 gmode, uint64 mid, const std::vector<GBE_DotaLobbyMemberState> &mems) {
        auto *game_entry = resp_proto.add_game_list();
        const uint32 resolved_start = start_time != 0 ? start_time : static_cast<uint32>(std::time(nullptr) - 300);
        game_entry->set_activate_time(resolved_start);
        game_entry->set_server_steam_id(srv_id);
        game_entry->set_lobby_id(lob_id);
        game_entry->set_lobby_type(1u);
        const int32 game_time = start_time != 0
            ? static_cast<int32>(std::time(nullptr)) - static_cast<int32>(start_time)
            : 300;
        game_entry->set_game_time(game_time);
        game_entry->set_delay(0u);
        game_entry->set_spectators(0u);
        game_entry->set_game_mode(gmode);
        game_entry->set_match_id(mid);
        for (const auto &member : mems) {
            if (member.account_id == 0) continue;
            auto *player_entry = game_entry->add_players();
            player_entry->set_account_id(member.account_id);
            player_entry->set_hero_id(member.hero_id);
            player_entry->set_team_slot(member.slot);
            player_entry->set_team(member.team);
        }
    };

    if (GBE_shared_dota_lobby_state.valid &&
        GBE_shared_dota_lobby_state.active &&
        GBE_shared_dota_lobby_state.game_state >= 1u &&
        GBE_shared_dota_lobby_state.server_id != 0) {
        append_game_entry(
            GBE_shared_dota_lobby_state.game_start_time,
            GBE_shared_dota_lobby_state.server_id,
            GBE_shared_dota_lobby_state.lobby_id,
            GBE_shared_dota_lobby_state.game_mode,
            GBE_shared_dota_lobby_state.match_id,
            GBE_shared_dota_lobby_state.members);
        found_game = true;
    } else {
        const std::vector<GBE_LocalLobby> snapshots = GBE_GetDotaGenericLobbySnapshots("8009_find_top_source_tv");
        for (const auto &snap : snapshots) {
            if (snap.game_state >= 1u && snap.server_id != 0 && snap.allow_spectating) {
                append_game_entry(snap.game_start_time, snap.server_id, snap.lobby_id, snap.game_mode, snap.match_id, snap.members);
                found_game = true;
                break;
            }
        }
    }

    resp_proto.set_specific_games(found_game ? 1u : 0u);

    std::string inner_response;
    GBE_BuildDotaJobReplyOrZeroHeaderPayload(
        GBE_kDotaFindTopSourceTVGamesResponse,
        has_request_job,
        request_job_id,
        resp_proto.SerializeAsString(),
        inner_response);
    GBE_SendDotaGcPacket(delivery, GBE_kDotaFindTopSourceTVGamesResponse, inner_response);

    GBE_GC_DebugLog("GC_DOTA_LOBBY",
        "[WATCH] FindTopSourceTVGames(%s) -> 8010 found=%d job=%llu local_valid=%d",
        delivery.wrapped ? "wrapped" : "direct",
        found_game ? 1 : 0,
        static_cast<unsigned long long>(request_job_id),
        GBE_shared_dota_lobby_state.valid ? 1 : 0);
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaSpectateFriendGameRequest(
    const std::string &request_body,
    const gbe::gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    gamecoordinator::dota::CMsgSpectateFriendGame req_proto;
    (void)req_proto.ParseFromArray(request_body.data(), static_cast<int>(request_body.size()));
    const uint64 spectate_target_steamid = req_proto.steam_id();

    uint64 spectate_server_steamid = 0;
    if (GBE_shared_dota_lobby_state.valid && GBE_shared_dota_lobby_state.server_id != 0) {
        spectate_server_steamid = GBE_shared_dota_lobby_state.server_id;
    } else {
        const std::vector<GBE_LocalLobby> snapshots = GBE_GetDotaGenericLobbySnapshots("7073_spectate_friend");
        for (const auto &snap : snapshots) {
            if (snap.game_state >= 1u && snap.server_id != 0) {
                spectate_server_steamid = snap.server_id;
                break;
            }
        }
    }
    if (spectate_server_steamid == 0)
        spectate_server_steamid = GBE_local_lobby.server_id;

    // Official GC always sends job_id_target = 0xFFFFFFFFFFFFFFFF when no source_job is set,
    // and omits field 5 (watch_live_result) on success (0).
    gamecoordinator::dota::CMsgSpectateFriendGameResponse resp_proto;
    resp_proto.set_server_steamid(spectate_server_steamid);
    std::string inner_response;
    const uint64 reply_job = has_request_job ? request_job_id : 0xFFFFFFFFFFFFFFFFULL;
    GBE_BuildDotaJobReplyPayload(7074u, reply_job, resp_proto.SerializeAsString(), inner_response);
    GBE_SendDotaGcPacket(delivery, 7074u, inner_response);

    GBE_GC_DebugLog("GC_DOTA_LOBBY",
        "[WATCH] SpectateFriendGame(%s) -> 7074 target=%llu server=0x%llx job=%llu",
        delivery.wrapped ? "wrapped" : "direct",
        static_cast<unsigned long long>(spectate_target_steamid),
        static_cast<unsigned long long>(spectate_server_steamid),
        static_cast<unsigned long long>(request_job_id));
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaWatchGameRequest(
    const std::string &request_body,
    const gbe::gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    gamecoordinator::dota::CMsgWatchGame req_proto;
    (void)req_proto.ParseFromArray(request_body.data(), static_cast<int>(request_body.size()));
    const uint64 watch_server_steamid = req_proto.server_steamid();

    uint32 source_tv_addr = 0;
    uint32 source_tv_port = 27020;
    uint64 tv_secret_code = 0;
    std::string connect_str;
    if (GBE_shared_dota_lobby_state.valid && !GBE_shared_dota_lobby_state.connect.empty()) {
        connect_str = GBE_shared_dota_lobby_state.connect;
    } else {
        const std::vector<GBE_LocalLobby> snapshots = GBE_GetDotaGenericLobbySnapshots("7091_watch_game");
        for (const auto &snap : snapshots) {
            if (snap.game_state >= 1u && snap.server_id != 0 && !snap.connect.empty()) {
                connect_str = snap.connect;
                if (snap.tv_secret_code != 0)
                    tv_secret_code = snap.tv_secret_code;
                if (snap.tv_port != 0)
                    source_tv_port = snap.tv_port;
                break;
            }
        }
    }
    if (tv_secret_code == 0 && GBE_local_lobby.tv_secret_code != 0)
        tv_secret_code = GBE_local_lobby.tv_secret_code;
    if (GBE_local_lobby.tv_port != 0)
        source_tv_port = GBE_local_lobby.tv_port;
    if (!connect_str.empty()) {
        const size_t colon = connect_str.find(":");
        const std::string ip_str = (colon != std::string::npos) ? connect_str.substr(0, colon) : connect_str;
        if (colon != std::string::npos) {
            const uint32 game_port = static_cast<uint32>(std::strtoul(connect_str.c_str() + colon + 1, nullptr, 10));
            if (game_port > 0) source_tv_port = game_port + 5;
        }
        unsigned int a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(ip_str.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
            source_tv_addr = (a << 24) | (b << 16) | (c << 8) | d;
        }
    }

    // 1. PENDING (watch_game_result = 0), always carrying job_id_target (0xFFFFFFFFFFFFFFFF when absent).
    {
        gamecoordinator::dota::CMsgWatchGameResponse pending_proto;
        pending_proto.set_watch_game_result(0u);
        std::string pending_inner;
        const uint64 pending_reply_job = has_request_job ? request_job_id : 0xFFFFFFFFFFFFFFFFULL;
        GBE_BuildDotaJobReplyPayload(7092u, pending_reply_job, pending_proto.SerializeAsString(), pending_inner);
        GBE_SendDotaGcPacket(delivery, 7092u, pending_inner);
    }

    // 2. READY (watch_game_result = 1) with SourceTV endpoint and secret code.
    const uint64 secret_code = (tv_secret_code != 0) ? tv_secret_code : (watch_server_steamid ^ 0x0514D449EDC24001ULL);
    {
        gamecoordinator::dota::CMsgWatchGameResponse ready_proto;
        ready_proto.set_watch_game_result(1u);
        if (source_tv_addr != 0) {
            ready_proto.set_source_tv_public_addr(source_tv_addr);
            ready_proto.set_source_tv_private_addr(source_tv_addr);
        }
        ready_proto.set_source_tv_port(source_tv_port);
        ready_proto.set_game_server_steamid(watch_server_steamid);
        ready_proto.set_watch_server_steamid(watch_server_steamid);
        ready_proto.set_watch_tv_unique_secret_code(secret_code);
        std::string ready_inner;
        GBE_BuildDotaJobReplyOrZeroHeaderPayload(7092u, false, 0, ready_proto.SerializeAsString(), ready_inner);
        GBE_SendDotaGcPacket(delivery, 7092u, ready_inner);
    }

    const CSteamID local_steam_id = settings->get_local_steam_id();
    GBE_GC_DebugLog("GC_DOTA_LOBBY",
        "[WATCH] WatchGame(%s) -> READY server=0x%llx tv_addr=0x%x tv_port=%u account=%u raw_secret=0x%llx sent_secret=0x%llx",
        delivery.wrapped ? "wrapped" : "direct",
        static_cast<unsigned long long>(watch_server_steamid),
        source_tv_addr,
        source_tv_port,
        local_steam_id.GetAccountID(),
        static_cast<unsigned long long>(tv_secret_code),
        static_cast<unsigned long long>(secret_code));
    return true;
}

bool Steam_Game_Coordinator::GBE_DispatchUnifiedDotaGcRoute(const gbe::gc::GcDecodedPacket &packet)
{
    static const gbe::gc::GcMessageRouter<Steam_Game_Coordinator> router = []() {
        gbe::gc::GcMessageRouter<Steam_Game_Coordinator> r;
        auto outer_ptr = [](const gbe::gc::GcDecodedPacket &p) -> const std::string * {
            return p.delivery.wrapped ? &p.delivery.outer_session_field_raw : nullptr;
        };

        r.Register(GBE_kDotaJoinChatChannel, "JoinChatChannel(7009)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaJoinChatChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLeaveChatChannel, "LeaveChatChannel(7272)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLeaveChatChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaChatMessage, "ChatMessage(7273)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaChatMessageRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyCreate, "PracticeLobbyCreate(7038)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            if (!p.has_source_job) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing request job for 7038 create request");
                return true;
            }
            return gc.GBE_HandleDotaPracticeLobbyCreateRequest(p.body, p.source_job_id, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLobbyList, "LobbyList(8011)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyListRequest(p.has_source_job, p.source_job_id, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaFriendPracticeLobbyListRequest, "FriendPracticeLobbyList(7111)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaFriendPracticeLobbyListRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kGCInviteToLobby, "InviteToLobby(4512)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaInviteToLobbyRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kGCLobbyInviteResponse, "LobbyInviteResponse(4513)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyInviteResponseRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyJoin, "PracticeLobbyJoin(7044)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyJoinRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyLeave, "PracticeLobbyLeave(7040)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyLeaveRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyLaunch, "PracticeLobbyLaunch(7041)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyLaunchRequest(p.delivery.wrapped, outer_ptr(p), p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaPracticeLobbySetDetails, "PracticeLobbySetDetails(7046)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbySetDetailsRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbySetTeamSlot, "PracticeLobbySetTeamSlot(7047)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbySetTeamSlotRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyKick, "PracticeLobbyKick(7081)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyKickRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyJoinBroadcastChannel, "JoinBroadcastChannel(7149)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyJoinBroadcastChannelRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLobbyUpdateBroadcastChannelInfo, "UpdateBroadcastChannelInfo(7367)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyUpdateBroadcastChannelInfoRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyCloseBroadcastChannel, "CloseBroadcastChannel(8054)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyCloseBroadcastChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaDestroyLobbyRequest, "DestroyLobby(8246)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaDestroyLobbyRequest(p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaAbandonCurrentGame, "AbandonCurrentGame(7035)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaAbandonCurrentGameRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaGameMatchSignOut, "GameMatchSignOut(7004)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaGameMatchSignOutRequest(p.delivery.wrapped, outer_ptr(p), p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaAddSocket, "AddSocket(1087)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaAddSocketRequest(reinterpret_cast<const uint8 *>(p.body.data()), p.body.size(), p.has_source_job, p.source_job_id);
        }, /*allow_direct=*/true, /*allow_wrapped=*/false);
        r.Register(GBE_kDotaFindTopSourceTVGames, "FindTopSourceTVGames(8009)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaFindTopSourceTVGamesRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7073u, "SpectateFriendGame(7073)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaSpectateFriendGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7091u, "WatchGame(7091)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaWatchGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        return r;
    }();
    return router.Dispatch(*this, packet);
}

bool Steam_Game_Coordinator::GBE_HandleDotaWrappedPostLoginRequest(const void *pubData, uint32 cubData)
{
    gbe::gc::GcDecodedPacket packet{};
    if (!gbe::gc::DecodeWrappedClientToGcPacket(
            settings->get_local_game_id().AppID(),
            settings->get_local_steam_id().ConvertToUint64(),
            pubData,
            cubData,
            packet)) {
        return false;
    }
    return GBE_DispatchUnifiedDotaGcRoute(packet);
}

bool Steam_Game_Coordinator::handle_dota_client_message(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    const uint32 masked_emsg = GBE_GC_MaskedEMsg(unMsgType);
    GBE_GC_DebugLog("GC_SEND_DOTA", "outer_emsg=%u len=%u", masked_emsg, cubData);

    GBE_RestoreSharedDotaLobbyState("handle_dota_client_message");

    if (masked_emsg == GBE_kEMsgGCServerHello) {
        GBE_RestoreSharedDotaLobbyState("server_hello");

        GBE_DotaServerHelloContext server_hello_context{};
        if (!GBE_ExtractDirectDotaServerHelloContext(unMsgType, pubData, cubData, server_hello_context)) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored direct ServerHello payload because parsing failed");
            return false;
        }

        GBE_last_dota_server_hello_context = server_hello_context;

        if (is_server && welcome_received) {
            GBE_GC_DebugLog(
                "GC_DOTA_SERVER_HELLO",
                "skipping ServerWelcome replay because server GC is already connected active_version=%u",
                server_hello_context.active_version
            );
            return true;
        }

        if (is_server) {
            std::queue<GC_Message> queued_messages = incoming_messages;
            while (!queued_messages.empty()) {
                if (GBE_GC_MaskedEMsg(queued_messages.front().msg_type) == EGCBaseClientMsg::k_EMsgGCServerWelcome) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "skipping ServerWelcome replay because one is already queued active_version=%u",
                        server_hello_context.active_version
                    );
                    return true;
                }
                queued_messages.pop();
            }
        }

        std::string welcome_message;
        const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
        const uint32 app_id = settings->get_local_game_id().AppID();
        if (!GBE_BuildDirectDotaServerWelcome(steam_id, app_id, server_hello_context, welcome_message)) {
            GBE_GC_DebugLog(
                "GC_SEND_DOTA",
                "failed to build ServerWelcome active_version=%u min_allowed=%u steamid=%llu",
                server_hello_context.active_version,
                server_hello_context.min_allowed_version,
                static_cast<unsigned long long>(steam_id)
            );
            return true;
        }

        GBE_GC_DebugLog(
            "GC_SEND_DOTA",
            "replaying ServerWelcome active_version=%u min_allowed=%u target_job=%llu direct=1",
            server_hello_context.active_version,
            server_hello_context.min_allowed_version,
            static_cast<unsigned long long>(server_hello_context.has_source_job ? server_hello_context.source_job_id : 0ull)
        );

        push_incoming_now(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);
        if (is_server && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            GBE_GC_DebugLog(
                "GC_DOTA_SERVER_HELLO",
                "queued immediate ServerWelcome for active lobby this=%p lobby_id=%llu size=%zu",
                static_cast<void *>(this),
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                welcome_message.size()
            );
        }

        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            if (is_server) {
                std::string runtime_cache_message;
                const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
                const uint32 owner_account_id = GBE_GetDotaLobbyOwnerAccountId();
                const bool launch_started = GBE_local_lobby.match_id != 0;
                const bool built_runtime_cache = GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(
                    GBE_local_lobby,
                    GBE_local_lobby.owner_name,
                    runtime_cache_message,
                    true);

                if (built_runtime_cache) {
                    GBE_RecordDotaLobbyCacheSubscriptionState(runtime_cache_message, "server_welcome_current_cache_subscribed");
                    push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "queued synthetic CacheSubscribed after ServerWelcome lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_started=%u owner_steam_id=%llu owner_account_id=%u size=%zu",
                        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        static_cast<unsigned long long>(GBE_local_lobby.match_id),
                        static_cast<unsigned long long>(GBE_local_lobby.server_id),
                        launch_started ? 1u : 0u,
                        static_cast<unsigned long long>(owner_steam_id),
                        owner_account_id,
                        runtime_cache_message.size()
                    );
                } else {
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "failed building synthetic CacheSubscribed after ServerWelcome lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
                        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        static_cast<unsigned long long>(GBE_local_lobby.match_id),
                        static_cast<unsigned long long>(GBE_local_lobby.server_id)
                    );
                }

                GBE_GC_DebugLog(
                    "GC_DOTA_SERVER_HELLO",
                    "skipping synthetic direct 7034 after ServerWelcome to match official launch timing lobby_id=%llu state=%u game_state=%u team=%u slot=%u",
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    GBE_local_lobby.owner_team,
                    GBE_local_lobby.owner_slot
                );
            }
        }

        return true;
    }

    if (masked_emsg != GBE_kEMsgGCClientHello && masked_emsg != GBE_kEMsgClientToGC)
        return GBE_HandleDotaDirectPostLoginRequest(unMsgType, pubData, cubData);

    GBE_DotaHelloContext hello_context{};
    bool direct_message = false;
    if (masked_emsg == GBE_kEMsgGCClientHello) {
        direct_message = true;
        if (!GBE_ExtractDirectDotaHelloContext(unMsgType, pubData, cubData, hello_context)) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored direct ClientHello payload because parsing failed");
            return false;
        }
    } else if (masked_emsg == GBE_kEMsgClientToGC) {
        if (!GBE_ExtractDotaHelloContext(pubData, cubData, hello_context)) {
            if (GBE_HandleDotaWrappedPostLoginRequest(pubData, cubData))
                return true;

            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored ClientToGC payload because it was not a valid Dota ClientHello or supported wrapped request");
            return false;
        }
    } else {
        GBE_GC_DebugLog("GC_SEND_DOTA", "ignored non-Dota-GC message emsg=%u", masked_emsg);
        return false;
    }

    std::string welcome_message;
    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint32 account_id = settings->get_local_steam_id().GetAccountID();
    const uint32 app_id = settings->get_local_game_id().AppID();

    const bool built = direct_message
        ? GBE_BuildDirectDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message)
        : GBE_BuildDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message);

    if (!built) {
        GBE_GC_DebugLog(
            "GC_SEND_DOTA",
            "failed to build ClientWelcome version=%u steamid=%llu accountid=%u",
            hello_context.version,
            static_cast<unsigned long long>(steam_id),
            account_id
        );
        return true;
    }

    GBE_GC_DebugLog(
        "GC_SEND_DOTA",
        "replaying ClientWelcome version=%u steamid=%llu accountid=%u target_job=%llu direct=%d",
        hello_context.version,
        static_cast<unsigned long long>(steam_id),
        account_id,
        static_cast<unsigned long long>(hello_context.has_source_job ? hello_context.source_job_id : 0ull),
        direct_message ? 1 : 0
    );

    push_incoming_now((direct_message ? GBE_kEMsgGCClientWelcome : GBE_kEMsgClientFromGC) | GBE_kProtoMask, welcome_message);
    if (direct_message)
        GBE_PushDotaLoginSyncMessages();
    return true;
}

void Steam_Game_Coordinator::GBE_ResetDotaPracticeLobbyLaunchPeripheralState()
{
    GBE_last_dota_direct_connect_callback_signature.clear();
}

bool Steam_Game_Coordinator::GBE_ShouldTrackDotaPracticeLobbyLateSteamChain() const
{
    return
        GBE_local_lobby.active &&
        GBE_local_lobby.lobby_id != 0;
}

void Steam_Game_Coordinator::GBE_UpdateDotaPracticeLobbyLaunchRichPresence(const char *status, const char *lobby_state, bool include_party, bool include_lobby)
{
    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    char lobby_value[512] = {};
    if (include_lobby) {
        const char *room_name = GBE_local_lobby.room_name.empty() ? "" : GBE_local_lobby.room_name.c_str();
        std::snprintf(
            lobby_value,
            sizeof(lobby_value),
            "lobby_id: %llu lobby_state: %s game_mode: DOTA_GAMEMODE_AP member_count: 1 max_member_count: 10 name: \"%s\" lobby_type: 1",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            lobby_state ? lobby_state : "SERVERSETUP",
            room_name
        );
    }

    steam_client->steam_friends->SetRichPresence("status", status ? status : "");
    steam_client->steam_friends->SetRichPresence("steam_display", status ? status : "");
    steam_client->steam_friends->SetRichPresence("num_params", "0");
    // Declare event levels for all known Battle Pass/event IDs
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, "1");
    }
    const std::string direct_connect_endpoint = include_party
        ? GBE_GetDotaPracticeLobbyFirstConnectEndpoint(GBE_local_lobby.connect)
        : std::string();
    if (!direct_connect_endpoint.empty()) {
        const std::string connect_command = std::string("+connect ") + direct_connect_endpoint;
        steam_client->steam_friends->SetRichPresence("connect", connect_command.c_str());
    } else {
        steam_client->steam_friends->SetRichPresence("connect", nullptr);
    }
    if (include_lobby) {
        steam_client->steam_friends->SetRichPresence("lobby", lobby_value);
    } else {
        steam_client->steam_friends->SetRichPresence("lobby", nullptr);
    }
    if (include_party) {
        steam_client->steam_friends->SetRichPresence("party", "party_state: IN_MATCH");
    } else {
        steam_client->steam_friends->SetRichPresence("party", nullptr);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "updated local launch rich presence status=%s lobby_state=%s include_party=%u include_lobby=%u lobby_id=%llu connect=%s",
        status ? status : "",
        lobby_state ? lobby_state : "",
        include_party ? 1u : 0u,
        include_lobby ? 1u : 0u,
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        direct_connect_endpoint.c_str()
    );
}

void Steam_Game_Coordinator::GBE_ClearDotaPracticeLobbyLaunchRichPresence()
{
    GBE_last_dota_launch_persona_signature.clear();
    GBE_last_dota_direct_connect_callback_signature.clear();

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    steam_client->steam_friends->SetRichPresence("status", nullptr);
    steam_client->steam_friends->SetRichPresence("steam_display", nullptr);
    steam_client->steam_friends->SetRichPresence("num_params", nullptr);
    // Clear event level keys for all known event IDs
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, nullptr);
    }
    steam_client->steam_friends->SetRichPresence("connect", nullptr);
    steam_client->steam_friends->SetRichPresence("lobby", nullptr);
    steam_client->steam_friends->SetRichPresence("party", nullptr);
}

void Steam_Game_Coordinator::GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2 || !callbacks)
        return;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || !GBE_local_lobby.lan)
        return;

    if (GBE_local_lobby.state != 2u || GBE_local_lobby.match_id == 0)
        return;

    const std::string endpoint = GBE_GetDotaPracticeLobbyFirstConnectEndpoint(GBE_local_lobby.connect);
    const uint32 endpoint_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(endpoint);
    if (endpoint.empty() || endpoint_ip == 0u)
        return;

    const uint64 local_steam_id = settings ? settings->get_local_steam_id().ConvertToUint64() : 0ull;
    const uint64 owner_steam_id = GBE_local_lobby.owner_steam_id != 0 ? GBE_local_lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    if (local_steam_id != 0ull && owner_steam_id != 0ull && local_steam_id == owner_steam_id) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping owner direct connect callback reason=%s lobby_id=%llu endpoint=%s owner=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str(),
            static_cast<unsigned long long>(owner_steam_id)
        );
        return;
    }

    const uint32 local_ip = network ? network->getOwnIP() : 0u;
    if (local_ip != 0u && local_ip == endpoint_ip) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping self-IP direct connect callback reason=%s lobby_id=%llu endpoint=%s local_ip=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str(),
            GBE_FormatIPv4(local_ip).c_str()
        );
        return;
    }

    std::string signature;
    signature.reserve(96);
    signature.append(std::to_string(GBE_local_lobby.lobby_id));
    signature.push_back('|');
    signature.append(std::to_string(GBE_local_lobby.match_id));
    signature.push_back('|');
    signature.append(endpoint);
    if (signature == GBE_last_dota_direct_connect_callback_signature) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate direct connect callback reason=%s lobby_id=%llu endpoint=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str()
        );
        return;
    }

    GameServerChangeRequested_t server_change{};
    std::strncpy(server_change.m_rgchServer, endpoint.c_str(), sizeof(server_change.m_rgchServer) - 1);
    callbacks->addCBResult(server_change.k_iCallback, &server_change, sizeof(server_change), 0.0);

    const std::string connect_command = std::string("+connect ") + endpoint;
    GameRichPresenceJoinRequested_t rich_join{};
    rich_join.m_steamIDFriend = CSteamID(owner_steam_id);
    std::strncpy(rich_join.m_rgchConnect, connect_command.c_str(), sizeof(rich_join.m_rgchConnect) - 1);
    callbacks->addCBResult(rich_join.k_iCallback, &rich_join, sizeof(rich_join), 0.25);

    GBE_last_dota_direct_connect_callback_signature = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "queued direct connect callbacks reason=%s lobby_id=%llu match_id=%llu endpoint=%s command=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        endpoint.c_str(),
        connect_command.c_str()
    );
}

void Steam_Game_Coordinator::GBE_MaybeQueueDotaPracticeLobbyLaunchPersonaState(const char *status, const char *lobby_state, bool include_party, bool include_lobby, const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2 || !status || !lobby_state || !include_lobby || GBE_local_lobby.lobby_id == 0) {
        if (!include_lobby)
            GBE_last_dota_launch_persona_signature.clear();
        return;
    }

    const char *template_hex = nullptr;
    if (std::strcmp(status, "#DOTA_RP_INIT") == 0 && std::strcmp(lobby_state, "SERVERSETUP") == 0 && !include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateInitServerSetupHex;
    } else if (std::strcmp(status, "#DOTA_RP_FINDING_MATCH") == 0 && std::strcmp(lobby_state, "SERVERSETUP") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateFindingMatchServerSetupHex;
    } else if (std::strcmp(status, "#DOTA_RP_FINDING_MATCH") == 0 && std::strcmp(lobby_state, "RUN") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateFindingMatchRunHex;
    } else if (std::strcmp(status, "#DOTA_RP_PRIVATE_LOBBY") == 0 && std::strcmp(lobby_state, "RUN") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStatePrivateLobbyRunHex;
    }

    if (!template_hex) {
        GBE_last_dota_launch_persona_signature.clear();
        return;
    }

    std::string signature;
    signature.reserve(96);
    signature.append(status);
    signature.push_back('|');
    signature.append(lobby_state);
    signature.push_back('|');
    signature.push_back(include_party ? '1' : '0');
    signature.push_back('|');
    signature.append(std::to_string(GBE_local_lobby.lobby_id));

    if (signature == GBE_last_dota_launch_persona_signature) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate launch persona reason=%s lobby_id=%llu signature=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            signature.c_str()
        );
        return;
    }

    std::string persona_message;
    const uint64 steam_id = settings ? settings->get_local_steam_id().ConvertToUint64() : 0ull;
    if (steam_id == 0 || !GBE_BuildDotaPersonaStatePeripheralMessage(template_hex, steam_id, GBE_local_lobby.lobby_id, persona_message)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building launch persona reason=%s lobby_id=%llu status=%s lobby_state=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            status,
            lobby_state
        );
        return;
    }

    // Rich Presence is already updated via ISteamFriends::SetRichPresence
    // (called by GBE_UpdateDotaPracticeLobbyLaunchRichPresence before this point).
    // Do not push 766 (CMsgClientPersonaState) into GC queue -- Dota does not handle it.
    GBE_last_dota_launch_persona_signature = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "built launch persona reason=%s lobby_id=%llu status=%s lobby_state=%s size=%zu (not queued, using SetRichPresence)",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        status,
        lobby_state,
        persona_message.size()
    );
}

void Steam_Game_Coordinator::GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(const char *reason)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)
        return;

    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped reapplying launch rich presence for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        return;
    }

    // Once the match is in HERO_SELECTION or later (state=2, game_state>=2),
    // the game engine takes over rich presence (showing hero name, level, etc.).
    // GC must not overwrite it.  This applies to BOTH the client GC (is_server=0)
    // and the server GC (is_server=1) in the host process, since they share the
    // same ISteamFriends interface and either one calling SetRichPresence will
    // clobber the engine's values.
    // Direct connect callback is still needed for reconnect scenarios, so we
    // call it unconditionally below (only for client GC).
    const bool engine_owns_rich_presence =
        !GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.game_state >= 2u;

    if (engine_owns_rich_presence) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping rich presence update (engine owns it during active match) reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        // Still allow direct connect callback for reconnect support.
        GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(reason);
        return;
    }

    const char *status = nullptr;
    const char *lobby_state = nullptr;
    bool include_party = false;
    const bool should_present_private_lobby =
        !GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.game_state >= 1u;

    if (GBE_local_lobby.abandon_postgame_active) {
        status = "#DOTA_RP_PRIVATE_LOBBY";
        lobby_state = "RUN";
        include_party = true;
    } else if (GBE_local_lobby.state == 2u) {
        if (should_present_private_lobby) {
            status = "#DOTA_RP_PRIVATE_LOBBY";
        } else {
            status = "#DOTA_RP_FINDING_MATCH";
        }
        lobby_state = "RUN";
        include_party = true;
    } else if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u) {
        if (GBE_local_lobby.server_id != 0) {
            status = "#DOTA_RP_FINDING_MATCH";
            lobby_state = "SERVERSETUP";
            include_party = true;
        } else {
            status = "#DOTA_RP_INIT";
            lobby_state = "SERVERSETUP";
            include_party = false;
        }
    }

    if (!status || !lobby_state)
        return;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "reapplying launch rich presence reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu status=%s lobby_state=%s include_party=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        status,
        lobby_state,
        include_party ? 1u : 0u
    );

    GBE_UpdateDotaPracticeLobbyLaunchRichPresence(status, lobby_state, include_party, !GBE_local_lobby.abandon_postgame_active);
    GBE_MaybeQueueDotaPracticeLobbyLaunchPersonaState(status, lobby_state, include_party, !GBE_local_lobby.abandon_postgame_active, reason);
    GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(reason);
}

void Steam_Game_Coordinator::GBE_FinalizeDotaAbandonAfterOtherLeftChannel(uint64 consumed_lobby_id, const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2 || !GBE_local_lobby.abandon_postgame_active)
        return;
    if (GBE_local_lobby.lobby_id == 0 || GBE_local_lobby.lobby_id != consumed_lobby_id)
        return;

    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Resetting abandon teardown state after 7014 retrieval LobbyID=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        reason ? reason : "unknown"
    );
    ResetGCMemory(reason ? reason : "7014_abandon_finalize", true, false);
}

void Steam_Game_Coordinator::GBE_FinalizeDotaNormalSignoutAfterCacheUnsubscribed(uint64 consumed_lobby_id, const char *reason)
{
    if (gc_profile != GC_PROFILE_DOTA2)
        return;

    if (!settings)
        return;

    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint64 shared_lobby_id = GBE_shared_dota_lobby_state.lobby_id;
    const uint64 lobby_id = consumed_lobby_id != 0 ? consumed_lobby_id : shared_lobby_id;
    const GBE_LocalLobby postgame_lobby = GBE_local_lobby;
    Steam_Game_Coordinator *client_target = this;
    if (is_server) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_game_coordinator)
            client_target = steam_client->steam_game_coordinator;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Finalizing normal signout after 25 retrieval LobbyID=%llu shared_lobby=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(shared_lobby_id),
        reason ? reason : "unknown"
    );

    if (settings->get_lobby().ConvertToUint64() != 0)
        settings->set_lobby(k_steamIDNil);

    if (client_target && !client_target->is_server && client_target != this) {
        client_target->GBE_ResetDotaPracticeLobbyLaunchPeripheralState();
        if (postgame_lobby.active && postgame_lobby.lobby_id != 0)
            client_target->GBE_local_lobby = postgame_lobby;
        client_target->GBE_last_dota_launch_state_pushed_game_state = 0;
    }
    GBE_ResetDotaPracticeLobbyLaunchPeripheralState();
    GBE_local_lobby = GBE_LocalLobby{};
    GBE_last_dota_launch_state_pushed_game_state = 0;
    GBE_shared_dota_lobby_state = GBE_SharedDotaLobbyState{};

    if (client_target && client_target->gc_profile == GC_PROFILE_DOTA2) {
        client_target->GBE_ClearDotaPracticeLobbyLaunchRichPresence();

        if (client_target != this && lobby_id != 0) {
            std::string client_response_25;
            if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, client_response_25)) {
                client_target->push_incoming_now(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, client_response_25);
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "queued normal signout client cache unsubscribe label=25 lobby_id=%llu size=%zu",
                    static_cast<unsigned long long>(lobby_id),
                    client_response_25.size()
                );
            } else {
                GBE_GC_DebugLog(
                    "GC_DOTA_SYNC",
                    "failed building normal signout client cache unsubscribe label=25 lobby_id=%llu",
                    static_cast<unsigned long long>(lobby_id)
                );
            }
        }
    }

    std::string persona_message;
    if (GBE_BuildDotaPersonaStatePeripheralMessage(GBE_kDotaAbandonPersonaStateInitHex, steam_id, lobby_id, persona_message)) {
        // Rich Presence handled via ISteamFriends::SetRichPresence.
        // Do not push 766 into GC queue -- Dota does not handle it.
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "built normal signout persona label=25_init lobby_id=%llu size=%zu (not queued, using SetRichPresence)",
            static_cast<unsigned long long>(lobby_id),
            persona_message.size()
        );
    } else {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building normal signout persona label=25_init lobby_id=%llu",
            static_cast<unsigned long long>(lobby_id)
        );
    }
}

// sends a message to the Game Coordinator
EGCResults Steam_Game_Coordinator::SendMessage_( uint32 unMsgType, const void *pubData, uint32 cubData )
{
    PRINT_DEBUG("0x%08X %u len %u", unMsgType, (~protobuf_mask) & unMsgType, cubData);
    GBE_GC_DebugLog("GC_SEND", "outer_emsg=%u len=%u", GBE_GC_MaskedEMsg(unMsgType), cubData);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if ((unMsgType & protobuf_mask) != 0) {
        GBE_LogGCProtoBoundary(
            "GC_SEND_HEADER",
            "send",
            static_cast<void *>(this),
            is_server,
            GBE_GC_MaskedEMsg(unMsgType),
            pubData,
            cubData
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            gbe::gc::GcDecodedPacket tap_pkt{};
            if (GBE_GC_MaskedEMsg(unMsgType) == GBE_kEMsgClientToGC &&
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

    if (!gc_initialized && gc_profile == GC_PROFILE_DOTA2) {
        GBE_GC_DebugLog("GC_SEND", "initializing GC lazily for Dota2 profile");
        initialize_gc();
    }

    if (!gc_initialized) {
        GBE_GC_DebugLog("GC_SEND", "gc not initialized, swallowing msg=%u", GBE_GC_MaskedEMsg(unMsgType));
        return k_EGCResultOK;
    }

    if (gc_profile == GC_PROFILE_DOTA2 && handle_dota_client_message(unMsgType, pubData, cubData)) {
        GBE_GC_DebugLog("GC_SEND", "handled by Dota2 replay path msg=%u", GBE_GC_MaskedEMsg(unMsgType));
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

// returns true if there is a message waiting from the game coordinator
bool Steam_Game_Coordinator::IsMessageAvailable( uint32 *pcubMsgSize )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if (!gc_initialized || incoming_messages.empty()) {
        GBE_GC_DebugLog(
            "GC_CALLBACK",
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

    GBE_GC_DebugLog(
        "GC_CALLBACK",
        "IsMessageAvailable this=%p gc_initialized=%u queue_size=%zu front_emsg=%u size=%u returning=1",
        static_cast<void *>(this),
        gc_initialized ? 1u : 0u,
        incoming_messages.size(),
        GBE_GC_MaskedEMsg(message.msg_type),
        *pcubMsgSize
    );

    return true;
}

// fills the provided buffer with the first message in the queue and returns k_EGCResultOK or 
// returns k_EGCResultNoMessage if there is no message waiting. pcubMsgSize is filled with the message size.
// If the provided buffer is not large enough to fit the entire message, k_EGCResultBufferTooSmall is returned
// and the message remains at the head of the queue.
EGCResults Steam_Game_Coordinator::RetrieveMessage( uint32 *punMsgType, void *pubDest, uint32 cubDest, uint32 *pcubMsgSize )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    const uint32 queued_emsg = incoming_messages.empty() ? 0u : GBE_GC_MaskedEMsg(incoming_messages.front().msg_type);
    GBE_GC_DebugLog(
        "GC_RETRIEVE",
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

    GC_Message &message = incoming_messages.front();

    uint32 outsize = static_cast<uint32>(message.msg_body.size());
    if (outsize > cubDest) {
        return k_EGCResultBufferTooSmall;
    }

    if (is_welcome_message(message)) {
        welcome_received = true;
        welcome_time = std::chrono::high_resolution_clock::now();
    }

    *punMsgType = message.msg_type;
    *pcubMsgSize = outsize;
    message.msg_body.copy(reinterpret_cast<char *>(pubDest), cubDest);

    const bool should_finalize_dota_abandon_after_7014 =
        gc_profile == GC_PROFILE_DOTA2 &&
        GBE_pending_dota_abandon_finalize_after_7014 &&
        GBE_GC_MaskedEMsg(*punMsgType) == GBE_kDotaOtherLeftChannel &&
        GBE_IsDotaOtherLeftChannelPayloadForChannel(message.msg_body, GBE_local_lobby.abandon_pre_postgame_chat_channel_id);
    const bool should_finalize_dota_normal_signout_after_25 =
        gc_profile == GC_PROFILE_DOTA2 &&
        GBE_pending_dota_normal_signout_finalize_after_25 &&
        GBE_GC_MaskedEMsg(*punMsgType) == GBE_kDotaCacheUnsubscribed;

    if ((message.msg_type & protobuf_mask) != 0) {
        GBE_LogGCProtoBoundary(
            "GC_RETRIEVE_HEADER",
            "recv",
            static_cast<void *>(this),
            is_server,
            GBE_GC_MaskedEMsg(message.msg_type),
            message.msg_body.data(),
            outsize
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            std::string inner_frame;
            if (GBE_GC_MaskedEMsg(message.msg_type) == GBE_kEMsgClientFromGC &&
                GBE_ExtractWrappedClientFromGCPayload(message.msg_body, 0u, inner_frame) &&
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
                if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, message.msg_type,
                                                  message.msg_body.data(), outsize, tap_pkt)) {
                    gbe::diag::RecordGcPacket(
                        gbe::diag::PacketDir::RecvFromGc, is_server, static_cast<const void *>(this),
                        app_id, tap_pkt.inner_emsg, false,
                        tap_pkt.has_target_job, tap_pkt.target_job_id,
                        tap_pkt.body.data(), tap_pkt.body.size());
                }
            }
        }
    }

    // Pop AFTER all reads of `message` so `message.msg_body` is never accessed after destruction!
    incoming_messages.pop();

    if (!incoming_messages.empty()) {
        GCMessageAvailable_t data{};
        data.m_nMessageSize = static_cast<uint32>(incoming_messages.front().msg_body.size());
        callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
        GBE_GC_DebugLog(
            "GC_CALLBACK",
            "reposted GCMessageAvailable_t after retrieving msg=%u this=%p next_emsg=%u remaining_queue=%zu pending_size=%zu size=%u",
            GBE_GC_MaskedEMsg(*punMsgType),
            static_cast<void *>(this),
            GBE_GC_MaskedEMsg(incoming_messages.front().msg_type),
            incoming_messages.size(),
            pending_messages.size(),
            data.m_nMessageSize
        );
    }

    if (should_finalize_dota_abandon_after_7014) {
        const uint64 finalize_lobby_id = GBE_pending_dota_abandon_finalize_lobby_id;
        GBE_pending_dota_abandon_finalize_after_7014 = false;
        GBE_pending_dota_abandon_finalize_lobby_id = 0;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed pending 7014; finalizing abandon teardown LobbyID=%llu channel=%llu",
            static_cast<unsigned long long>(finalize_lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.abandon_pre_postgame_chat_channel_id)
        );
        GBE_FinalizeDotaAbandonAfterOtherLeftChannel(finalize_lobby_id, "7014_pre_postgame_retrieved");
    }

    if (should_finalize_dota_normal_signout_after_25) {
        const uint64 finalize_lobby_id = GBE_pending_dota_normal_signout_finalize_lobby_id;
        GBE_pending_dota_normal_signout_finalize_after_25 = false;
        GBE_pending_dota_normal_signout_finalize_lobby_id = 0;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed normal signout 25; finalizing postgame teardown LobbyID=%llu",
            static_cast<unsigned long long>(finalize_lobby_id)
        );
        GBE_FinalizeDotaNormalSignoutAfterCacheUnsubscribed(finalize_lobby_id, "7004_signout_after_25_retrieved");
    }

    if (gc_profile == GC_PROFILE_DOTA2 &&
        GBE_pending_reset_after_cache_unsubscribed &&
        GBE_GC_MaskedEMsg(*punMsgType) == GBE_kDotaCacheUnsubscribed) {
        const uint64 pending_lobby_id = GBE_pending_reset_after_cache_unsubscribed_lobby_id;
        GBE_pending_reset_after_cache_unsubscribed = false;
        GBE_pending_reset_after_cache_unsubscribed_lobby_id = 0;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed pending 25; applying deferred current-game reset for LobbyID=%llu",
            static_cast<unsigned long long>(pending_lobby_id)
        );
        ResetGCMemory("7035_disconnect_current_game_after_25", true, true);
    }

    GBE_GC_DebugLog(
        "GC_RETRIEVE",
        "returned_emsg=%u this=%p size=%u remaining_queue=%zu pending_size=%zu",
        GBE_GC_MaskedEMsg(*punMsgType),
        static_cast<void *>(this),
        outsize,
        incoming_messages.size(),
        pending_messages.size()
    );

    return k_EGCResultOK;
}

// server requested our inventory
void Steam_Game_Coordinator::network_callback_inventory_request(Common_Message *msg)
{
    // Server instance should never receive this.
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

    for (const Econ_Item &item : items) {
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

    PRINT_DEBUG("server requested inventory, sent %u items", static_cast<uint32>(items.size()));
}

// user sent their inventory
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

    // For unsolicited pushes (api_call == 0, e.g. from Dota 2 equip broadcast),
    // skip the pending request check.
    bool is_unsolicited = (api_call == 0);

    if (!is_unsolicited) {
        // Find this pending request.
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

        // Check custom name and custom description limits.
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

    // [Dota 2 LAN] When the server GC receives a remote player's inventory,
    // build and inject a player item CacheSubscribed so the dedicated server
    // knows that player's equipped cosmetics for wearable loading.
    if (is_server && gc_profile == GC_PROFILE_DOTA2 && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
        std::vector<const Econ_Item *> equipped_items;
        for (const Econ_Item &item : items) {
            if (!item.equip_states.empty())
                equipped_items.push_back(&item);
        }

        if (!equipped_items.empty()) {
            const CSteamID player_steam_id(user_steamid);

            // For the lobby owner (host), push CacheUnsubscribed first to
            // force the engine to re-evaluate equipped items and spawn
            // wearables for an already-spawned hero.
            const bool is_owner = (user_steamid == GBE_GetDotaLobbyOwnerSteamId());
            // Push to server GC so remote players see cosmetics
            GBE_PushDotaPlayerEquippedItemsCacheToGC(this, player_steam_id, items, is_owner, is_owner ? "inventory_response_owner_resubscribe_server" : "inventory_response_remote_subscribe");

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "pushed %s player item CacheSubscribed for server after inventory response: steam64=%llu equipped_items=%zu total_items=%zu unsub_first=%d",
                is_owner ? "owner" : "remote",
                static_cast<unsigned long long>(user_steamid),
                equipped_items.size(),
                items.size(),
                is_owner ? 1 : 0
            );
        }
    }
}

// user updated an item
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

// user deleted an item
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

// user wants to respawn after loadout change
void Steam_Game_Coordinator::network_callback_respawn_request(Common_Message *msg)
{
    if (!is_server)
        return;

    uint64 user_steamid = msg->source_id();
    if (!all_user_items.count(user_steamid))
        return;

    callback_respawn_request(user_steamid);
}

// only triggered when we have a message
void Steam_Game_Coordinator::network_callback(Common_Message *msg)
{
    if (msg->source_id() == settings->get_local_steam_id().ConvertToUint64()) return;

    if (msg->has_gameserver_items_messages()) {
        switch (msg->gameserver_items_messages().type()) {
        // server requested our inventory
        case GameServer_Items_Messages::Request_Inventory:
            network_callback_inventory_request(msg);
        break;

        // user sent their inventory
        case GameServer_Items_Messages::Response_Inventory:
            network_callback_inventory_response(msg);
        break;

        // user updated an item
        case GameServer_Items_Messages::Request_UpdateItem:
            network_callback_item_update(msg);
        break;

        // user deleted an item
        case GameServer_Items_Messages::Request_DeleteItem:
            network_callback_item_deletion(msg);
        break;

        // user wants to respawn after loadout change
        case GameServer_Items_Messages::Request_Respawn:
            network_callback_respawn_request(msg);
        break;

        default:
            PRINT_DEBUG("unhandled type %i", (int)msg->gameserver_items_messages().type());
        break;
        }
    } else if (msg->has_friend_messages()) {
        if (GBE_HandleDotaFriendLobbyInviteMessage(msg))
            return;
    } else if (msg->has_steam_messages()) {
        if (GBE_HandleDotaNetworkLobbyInviteMessage(msg))
            return;
        if (GBE_HandleDotaNetworkChatMessage(msg))
            return;
    } else if (msg->has_low_level()) {
        if (!is_server && gc_initialized) {
            CSteamID user_steamid;
            user_steamid.SetFromUint64(msg->source_id());

            if (user_steamid.BIndividualAccount()) {
                // Client needs to know other players' inventories as well since the game uses them to
                // validate cosmetic items.
                switch (msg->low_level().type()) {
                case Low_Level::CONNECT:
                    request_user_items(user_steamid, generate_steam_api_call_id(), true);
                break;

                case Low_Level::DISCONNECT:
                    remove_user_items(user_steamid);
                    if (gc_profile == GC_PROFILE_DOTA2) {
                        Steam_Client *steam_client = get_steam_client();
                        if (steam_client && steam_client->steam_matchmaking)
                            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
                        if (GBE_MaybeHandleDotaPracticeLobbyKicked("network_low_level_disconnect"))
                            break;
                        GBE_MaybeNotifyDotaPracticeLobbyMembersChanged("network_low_level_disconnect");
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

    // [Dota 2 LAN] Throttle lobby state polling during an active LAN match to
    // reduce mutex contention with the engine's networking thread.  Lobby state
    // changes (player disconnect, game_state advance, PostGame transition) are
    // second-granularity events; 500ms latency is imperceptible.
    {
        bool skip_lobby_poll = false;
        if (!is_server && gc_profile == GC_PROFILE_DOTA2 &&
            GBE_local_lobby.active && GBE_local_lobby.lan &&
            GBE_local_lobby.state == 2u && GBE_local_lobby.match_id != 0ull) {
            if (!check_timedout(GBE_last_lobby_poll_time, 0.5))
                skip_lobby_poll = true;
            else
                GBE_last_lobby_poll_time = std::chrono::high_resolution_clock::now();
        }
        if (!skip_lobby_poll) {
            if (!GBE_MaybeHandleDotaPracticeLobbyKicked("run_callbacks_generic_lobby_members_changed"))
                GBE_MaybeNotifyDotaPracticeLobbyMembersChanged("run_callbacks_generic_lobby_members_changed");
        }
    }

    // [Dota 2 LAN] Once per match, when the client detects an active lobby with
    // a server, broadcast equipped items to the gameserver so it can build
    // CacheSubscribed for this player.  This handles items equipped in the armory
    // before the game starts (when no gameserver existed yet to receive them).
    if (!is_server && gc_profile == GC_PROFILE_DOTA2 &&
        GBE_local_lobby.active && GBE_local_lobby.server_id != 0 && GBE_local_lobby.state >= 1u) {
        static uint64 s_last_broadcast_match_id = 0;
        if (s_last_broadcast_match_id != GBE_local_lobby.match_id && GBE_local_lobby.match_id != 0) {
            s_last_broadcast_match_id = GBE_local_lobby.match_id;

            std::vector<const Econ_Item *> equipped_items;
            for (const auto &item : items) {
                if (!item.equip_states.empty())
                    equipped_items.push_back(&item);
            }

            if (!equipped_items.empty()) {
                auto response_msg = new GameServer_Items_Messages::InventoryResponse();
                response_msg->set_steam_api_call(0);  // unsolicited push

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
                    "broadcast initial equipped items to gameservers: steam64=%llu equipped_items=%zu match_id=%llu",
                    static_cast<unsigned long long>(settings->get_local_steam_id().ConvertToUint64()),
                    equipped_items.size(),
                    static_cast<unsigned long long>(GBE_local_lobby.match_id)
                );
            }
        }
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
            GBE_ApplyQueuedLobbyState(*it);
            incoming_messages.push(*it);

            GCMessageAvailable_t data{};
            data.m_nMessageSize = static_cast<uint32>(it->msg_body.size());
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);

            GBE_GC_DebugLog(
                "GC_CALLBACK",
                "moved pending msg=%u this=%p to incoming queue_size=%zu pending_size_before_erase=%zu size=%u and posted GCMessageAvailable_t",
                GBE_GC_MaskedEMsg(it->msg_type),
                static_cast<void *>(this),
                incoming_messages.size(),
                pending_messages.size(),
                data.m_nMessageSize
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
