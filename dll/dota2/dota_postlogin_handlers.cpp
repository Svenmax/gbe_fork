/* Dota 2 Login Sync, Welcome Handshake & Unified GC Router Dispatch */

#include "dota2/dota_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"
#include "gc_common/gc_message_router.h"

#include <cstring>
#include <string>
#include <vector>

#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <dota/dota_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

namespace gbe {
namespace dota {

bool DotaGcCoordinator::ReplayHostEquippedItemsAndRefreshWearables(
    uint64 owner_steam_id,
    uint64 source_job,
    const char *reason,
    bool force_local_wearable_refresh)
{
    if (!is_server_ || owner_steam_id == 0ull)
        return false;

    DotaGcCoordinator *client_dota = PeerCoordinator();
    if (!client_dota)
        return false;

    Steam_Game_Coordinator &client_gc = client_dota->host();
    const CSteamID owner_id(owner_steam_id);
    const auto &client_items = client_gc.get_items();
    const char *safe_reason = reason ? reason : "host_equip_replay";

    const bool server_refreshed = GBE_PushDotaPlayerEquippedItemsCacheToGC(
        &host_,
        owner_id,
        client_items,
        true,
        safe_reason);

    const DotaLobbyState lobby = CurrentLobby();
    const uint32 owner_hero_id = lobby.owner_hero_id;
    auto &hub = GetDotaSessionHub();
    if (owner_hero_id != 0u &&
        (force_local_wearable_refresh ||
         !hub.HasRefreshedHostLocalWearables(lobby.lobby_id, owner_steam_id, owner_hero_id))) {
        const bool server_updated = GBE_PushDotaHeroEquippedItemUpdatesToGC(
            &host_,
            owner_id,
            owner_hero_id,
            client_items,
            safe_reason);
        const bool client_updated = GBE_PushDotaHeroEquippedItemUpdatesToClientGC(
            &client_gc,
            owner_id,
            owner_hero_id,
            client_items,
            safe_reason);
        if (client_updated || server_updated || server_refreshed) {
            host_.request_wearable_respawn(owner_id, 0.1);
            host_.request_wearable_respawn(owner_id, 1.5);
            client_gc.request_wearable_respawn(owner_id, 0.1);
            client_gc.request_wearable_respawn(owner_id, 1.5);
            hub.MarkHostLocalWearablesRefreshed(lobby.lobby_id, owner_steam_id, owner_hero_id);
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "requested host wearable refresh (dual 1029 + server/client SOUpdate26): steam64=%llu hero_id=%u lobby_id=%llu source_job=%llu client_updated=%u server_updated=%u server_refreshed=%u reason=%s",
                static_cast<unsigned long long>(owner_steam_id),
                owner_hero_id,
                static_cast<unsigned long long>(lobby.lobby_id),
                static_cast<unsigned long long>(source_job),
                client_updated ? 1u : 0u,
                server_updated ? 1u : 0u,
                server_refreshed ? 1u : 0u,
                safe_reason);
        }
    }

    return server_refreshed;
}

void DotaGcCoordinator::MaybePrimeServerWelcomeFromCache(const char *reason)
{
    const GBE_DotaServerHelloContext cached_hello = GetDotaSessionHub().last_server_hello();
    if (!is_server_ || !cached_hello.valid)
        return;

    if (!host_.is_gc_initialized())
        host_.initialize_gc();

    SyncInstanceCursors("prime_server_welcome");
    const DotaLobbyState lobby = CurrentLobby();

    if (!lobby.active || lobby.lobby_id == 0 || host_.has_welcome_received())
        return;

    if (ShouldSuppressAbandonedLobby(lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "skipping cached ServerWelcome for suppressed abandoned lobby reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id));
        return;
    }

    if (host_.has_queued_incoming_emsg(EGCBaseClientMsg::k_EMsgGCServerWelcome))
        return;

    std::string welcome_message;
    if (!GBE_BuildDirectDotaServerWelcome(
            LocalSteamId64(),
            LocalAppId(),
            cached_hello,
            welcome_message)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "failed priming cached ServerWelcome reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id));
        return;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "priming cached ServerWelcome reason=%s lobby_id=%llu size=%zu active_version=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(lobby.lobby_id),
        welcome_message.size(),
        cached_hello.active_version);
    host_.push_incoming_immediate(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);

    std::string runtime_cache_message;
    const bool built_runtime_cache = BuildAuthoritativePracticeLobbyCacheSubscribed(
        lobby,
        lobby.owner_name,
        runtime_cache_message,
        true);

    if (built_runtime_cache && !ShouldSuppressAbandonedLobby(lobby.lobby_id)) {
        RecordLobbyCacheSubscriptionState(runtime_cache_message, "prime_server_welcome_current_cache_subscribed");
        host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
    }
}

void DotaGcCoordinator::PushLoginSyncMessages(const gc::GcDeliveryContext &delivery)
{
    if (login_sync_sent_)
        return;

    const uint64 steam_id = LocalSteamId64();
    const uint32 account_id = LocalAccountId();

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
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed to build CacheSubscribed replay steamid=%llu accountid=%u",
                        static_cast<unsigned long long>(steam_id), account_id);
        return;
    }

    if (!PatchLoginCacheSubscribedInventory(cache_subscribed_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed patching login CacheSubscribed inventory steamid=%llu accountid=%u",
                        static_cast<unsigned long long>(steam_id), account_id);
    }

    GBE_GC_DebugLog("GC_DOTA_SYNC", "queueing CacheSubscribed replay size=%zu steamid=%llu accountid=%u wrapped=%d",
                    cache_subscribed_message.size(), static_cast<unsigned long long>(steam_id), account_id,
                    delivery.wrapped ? 1 : 0);
    login_sync_sent_ = SendGcPacket(delivery, 24u, cache_subscribed_message);
}

std::string DotaGcCoordinator::ResolveAccountPersonaName(uint32 target_account_id) const
{
    if (target_account_id == 0u || target_account_id == LocalAccountId())
        return LocalPlayerName();

    const DotaLobbyState lobby = CurrentLobby();
    if (lobby.valid) {
        if (lobby.owner_account_id == target_account_id && !lobby.owner_name.empty())
            return lobby.owner_name;
        for (const auto &member : lobby.members) {
            if (member.account_id == target_account_id && !member.name.empty() && member.name != "Lobby Host")
                return member.name;
        }
    }

    Steam_Client *sc = get_steam_client();
    if (sc && sc->steam_friends) {
        const CSteamID target_sid(target_account_id, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeIndividual);
        const char *friend_name = sc->steam_friends->GetFriendPersonaName(target_sid);
        if (friend_name && friend_name[0] != '\0' && std::strcmp(friend_name, "Unknown User") != 0)
            return std::string(friend_name);
    }

    return std::to_string(target_account_id);
}

bool DotaGcCoordinator::HandleBatchPlayerResourcesRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();

    std::vector<uint32> account_ids;
    if (!GBE_ExtractProtoPackedUint32Field(body, body_size, GBE_FindProtoField(body, body_size, 1), account_ids) || account_ids.empty()) {
        account_ids.push_back(LocalAccountId());
    }

    std::string response_message;
    if (!GBE_BuildDota7451BatchPlayerResourcesResponsePayload(
            account_ids, packet.has_source_job, packet.source_job_id, response_message)) {
        return true;
    }

    SendGcPacket(packet.delivery, 7451u, response_message);

    if (is_server_) {
        DotaGcCoordinator *client_dota = PeerCoordinator();
        Steam_Game_Coordinator *client_gc = client_dota ? &client_dota->host() : nullptr;
        const uint64 host_client_sid = client_dota ? client_dota->LocalSteamId64() : 0ull;

        for (uint32 target_account_id : account_ids) {
            if (target_account_id == 0u)
                continue;
            const CSteamID player_steam_id(target_account_id, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeIndividual);
            const uint64 player_steam64 = player_steam_id.ConvertToUint64();
            const bool is_host_player = (host_client_sid != 0ull && player_steam64 == host_client_sid);

            const std::vector<Econ_Item> *source_items = nullptr;
            if (is_host_player && client_gc) {
                source_items = &client_gc->get_items();
            } else if (host_.has_items_for_user(player_steam_id)) {
                source_items = &host_.get_items_for_user(player_steam_id);
            }

            if (source_items && !source_items->empty()) {
                (void)GBE_PushDotaPlayerEquippedItemsCacheToGC(
                    &host_, player_steam_id, *source_items, true, "7450_batch_player_resources");
            }
        }
    }

    return true;
}

bool DotaGcCoordinator::HandleConnectedPlayersRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();
    const uint32 request_emsg = packet.inner_emsg;
    const bool has_source_job = packet.has_source_job;
    const uint64 source_job = packet.source_job_id;

    const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
    DotaLobbyState lobby = CurrentLobby();

    if (lobby.active && lobby.lobby_id != 0 && lobby.match_id != 0 && (lobby.server_id != 0 || !lobby.connect.empty())) {
        const uint64 owner_steam64 = GetLobbyOwnerSteamId();

        // Process ALL repeated player drafts (not just index 0).
        for (const auto &draft : request_shape.drafts) {
            if (draft.steam_id == 0ull)
                continue;
            const uint32 slot_1based = draft.has_team_slot ? (draft.team_slot + 1u) : 0u;
            bool need_draft_mutate = false;
            if (draft.steam_id == owner_steam64) {
                if ((draft.has_team && lobby.owner_team != draft.team) ||
                    (slot_1based != 0u && lobby.owner_slot != slot_1based)) {
                    need_draft_mutate = true;
                }
            }
            for (const auto &m : lobby.members) {
                if (m.steam_id == draft.steam_id) {
                    if ((draft.has_team && m.team != draft.team) ||
                        (slot_1based != 0u && m.slot != slot_1based)) {
                        need_draft_mutate = true;
                    }
                    break;
                }
            }
            if (need_draft_mutate) {
                lobby = MutateAuthoritativeLobby("7034_draft_team_slot", [&](DotaLobbyState &s) {
                    if (draft.steam_id == owner_steam64) {
                        if (draft.has_team)
                            s.owner_team = draft.team;
                        if (slot_1based != 0u)
                            s.owner_slot = slot_1based;
                    }
                    for (auto &m : s.members) {
                        if (m.steam_id == draft.steam_id) {
                            if (draft.has_team)
                                m.team = draft.team;
                            if (slot_1based != 0u)
                                m.slot = slot_1based;
                        }
                    }
                });
            }
        }

        // Process ALL repeated connected players (hero assignments + connection status).
        for (const auto &cp : request_shape.connected_players) {
            if (cp.steam_id == 0ull)
                continue;
            if (cp.has_hero_id && cp.hero_id != 0u) {
                bool hero_changed = (cp.steam_id == owner_steam64 && lobby.owner_hero_id != cp.hero_id);
                if (!hero_changed) {
                    for (const auto &m : lobby.members) {
                        if (m.steam_id == cp.steam_id && m.hero_id != cp.hero_id) {
                            hero_changed = true;
                            break;
                        }
                    }
                }
                if (hero_changed) {
                    lobby = MutateAuthoritativeLobby("7034_connected_player_hero", [&](DotaLobbyState &s) {
                        if (cp.steam_id == owner_steam64)
                            s.owner_hero_id = cp.hero_id;
                        for (auto &member : s.members) {
                            if (member.steam_id == cp.steam_id)
                                member.hero_id = cp.hero_id;
                        }
                    });

                    if (is_server_ && cp.steam_id == owner_steam64) {
                        if (ReplayHostEquippedItemsAndRefreshWearables(owner_steam64, source_job, "7034_owner_hero_known_server", true)) {
                            if (request_shape.has_game_state && request_shape.game_state == 4u) {
                                GetDotaSessionHub().MarkHostPreGameEquipPushed(lobby.lobby_id, owner_steam64, lobby.owner_hero_id);
                            }
                        }
                    }
                }
            }
            if (SetLobbyMemberConnected(cp.steam_id, true, "7034_connected_player"))
                lobby = CurrentLobby();
        }

        // Process ALL repeated disconnected players.
        for (const auto &dp : request_shape.disconnected_players) {
            if (dp.steam_id == 0ull)
                continue;
            if (SetLobbyMemberConnected(dp.steam_id, false, "7034_disconnected_player"))
                lobby = CurrentLobby();
        }

        if (lobby.state == 1u &&
            lobby.game_state == 0u &&
            lobby.launch_phase >= GBE_kDotaLaunchPhaseSetupSynced &&
            lobby.launch_4511_seen) {
            if (TryAdvanceLaunchToRun("runtime packet after matched 4511/7034", request_emsg, source_job, "7034_launch_run_after_4511"))
                lobby = CurrentLobby();
        }

        const bool request_advances_to_hero_selection = request_shape.has_game_state && request_shape.game_state >= 2u;
        const bool request_advances_to_strategy_time =
            (request_shape.has_game_state && request_shape.game_state >= 3u) ||
            (request_shape.has_send_reason && request_shape.send_reason == 10u);

        if (lobby.state == 2u && lobby.game_state == 1u) {
            if (!TryQueueRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 wait_for_players", request_emsg, source_job, 2u, 1u))
                return true;
            lobby = CurrentLobby();
            if (request_advances_to_hero_selection) {
                uint32 remote_count = 0u;
                uint32 connected_remote_count = 0u;
                if (!ShouldHoldLanLaunchForRemoteMembers(2u, &remote_count, &connected_remote_count)) {
                    (void)TryQueueRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 hero_selection", request_emsg, source_job, 2u, 2u);
                    lobby = CurrentLobby();
                }
            }
        }

        if (lobby.state == 2u && lobby.game_state == 0u && lobby.launch_phase >= GBE_kDotaLaunchPhaseRunQueued) {
            (void)TryQueuePrelaunch021("runtime wait_for_players after 7034", request_emsg, source_job);
            lobby = CurrentLobby();
        }

        if (lobby.state == 2u && lobby.game_state == 2u && request_advances_to_strategy_time) {
            uint32 remote_count = 0u;
            uint32 connected_remote_count = 0u;
            if (!ShouldHoldLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                (void)TryQueueRuntimeLobbyDetailsUpdate("runtime packet after 8330/7034 strategy_time", request_emsg, source_job, 2u, 3u);
                lobby = CurrentLobby();
            }
        }

        if (lobby.state == 2u &&
            lobby.game_state == 2u &&
            request_shape.has_game_state && request_shape.game_state == 2u &&
            request_shape.has_send_reason && request_shape.send_reason == 2u &&
            lobby.game_mode == 1u) {
            uint32 remote_count = 0u;
            uint32 connected_remote_count = 0u;
            if (!ShouldHoldLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                // Rebuild the payload from live state when due. Repeated polls must not extend the deadline.
                const uint64 generation = GetDotaSessionHub().session_generation();
                if (strategy_fallback_due_ == std::chrono::steady_clock::time_point{} ||
                    strategy_fallback_generation_ != generation) {
                    strategy_fallback_generation_ = generation;
                    strategy_fallback_due_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                }
            }
        }

        if (!(lobby.state == 2u && lobby.game_state == 10u)) {
            (void)SendPracticeLobbyDetailsUpdate(packet.delivery, "7034_launch_poll");
            lobby = CurrentLobby();
        }
    }

    lobby = CurrentLobby();
    DotaGcCoordinator *client_dota = PeerCoordinator();
    const uint64 owner_steam64 = GetLobbyOwnerSteamId();

    if (is_server_ && lobby.active && lobby.lobby_id != 0 &&
        lobby.owner_hero_id != 0u && owner_steam64 != 0ull &&
        !GetDotaSessionHub().HasRefreshedHostLocalWearables(lobby.lobby_id, owner_steam64, lobby.owner_hero_id)) {
        (void)ReplayHostEquippedItemsAndRefreshWearables(owner_steam64, source_job, "7034_shared_owner_hero_equip_replay", false);
    }

    if (is_server_ &&
        request_shape.has_game_state && request_shape.game_state == 4u &&
        lobby.active && lobby.state == 2u &&
        client_dota && owner_steam64 != 0ull) {
        auto &hub = GetDotaSessionHub();
        const uint32 current_hero_id = lobby.owner_hero_id;
        if (current_hero_id != 0u) {
            if (!hub.HasPushedHostPreGameEquip(lobby.lobby_id, owner_steam64, current_hero_id)) {
                if (ReplayHostEquippedItemsAndRefreshWearables(owner_steam64, source_job, "7034_pregame_host_equip_repush", true)) {
                    hub.MarkHostPreGameEquipPushed(lobby.lobby_id, owner_steam64, current_hero_id);
                    host_showcase_equip_pushed_ = true;
                }
            }
        } else if (!host_showcase_equip_pushed_) {
            const CSteamID owner_steam_id(owner_steam64);
            if (GBE_PushDotaPlayerEquippedItemsCacheToGC(
                    &host_,
                    owner_steam_id,
                    client_dota->host().get_items(),
                    true,
                    "7034_pregame_server_prime_before_hero_known")) {
                host_showcase_equip_pushed_ = true;
            }
        }
    }

    lobby = CurrentLobby();
    std::string response_message;
    if (!GBE_BuildDota7034ConnectedPlayersResponsePayload(
            owner_steam64,
            lobby.state,
            lobby.game_state,
            lobby.owner_team,
            lobby.owner_slot,
            lobby.members,
            request_shape,
            has_source_job,
            source_job,
            response_message)) {
        return true;
    }

    SendGcPacket(packet.delivery, 7034u, response_message);
    return true;
}

bool DotaGcCoordinator::HandleCacheSubscriptionRefreshRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();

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

    const DotaLobbyState lobby = CurrentLobby();
    if (lobby.active && requested_owner_type == 3u && requested_owner_id != 0 && requested_owner_id == lobby.lobby_id) {
        std::string response_message;
        if (GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
                lobby.lobby_id,
                lobby.has_cache_version,
                lobby.cache_version,
                lobby.has_cache_service_id,
                lobby.cache_service_id,
                lobby.cache_service_list,
                lobby.has_cache_sync_version,
                lobby.cache_sync_version,
                response_message)) {
            SendGcPacket(packet.delivery, GBE_kDotaCacheSubscribedUpToDate, response_message);
        }
    }
    return true;
}

bool DotaGcCoordinator::HandleLeaverDetectedRequest(const gc::GcDecodedPacket &packet)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return true;

    gamecoordinator::dota::CMsgLeaverDetected req_proto;
    (void)req_proto.ParseFromArray(packet.body.data(), static_cast<int>(packet.body.size()));
    const uint64 leaver_steam_id = req_proto.steam_id();
    const uint32 leaver_status = req_proto.leaver_status();

    if (leaver_steam_id != 0ull && leaver_status != 0u) {
        bool updated = false;
        MutateAuthoritativeLobby("7072_leaver_detected", [&](DotaLobbyState &s) {
            if (leaver_steam_id == s.owner_steam_id && s.owner_connected) {
                s.owner_connected = false;
                updated = true;
            }
            for (auto &member : s.members) {
                if (member.steam_id == leaver_steam_id) {
                    if (member.leaver_status != leaver_status || member.connected) {
                        member.leaver_status = leaver_status;
                        member.connected = false;
                        updated = true;
                    }
                    break;
                }
            }
        });
        if (updated) {
            SendPracticeLobbyDetailsUpdate(packet.delivery, "7072_leaver_detected");
        }
    }
    return true;
}

bool DotaGcCoordinator::HandleLanServerAvailableRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();

    uint64 lobby_id = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), lobby_id);

    const DotaLobbyState lobby = CurrentLobby();
    const bool matches_local_lobby = (lobby_id != 0 && lobby_id == lobby.lobby_id);
    if (matches_local_lobby) {
        if (!lobby.launch_4511_seen) {
            MutateAuthoritativeLobby("4511_lan_server_available_seen", [](DotaLobbyState &s) {
                s.launch_4511_seen = true;
            });
        }
        TrySyncLobbyServerIdFromGameServer("4511_lan_server_available");
    }

    uint32 front_emsg = 0;
    uint32 front_size = 0;
    if (matches_local_lobby && host_.peek_front_incoming_message(&front_emsg, &front_size)) {
        host_.post_message_available_callback(front_size);
    }
    return true;
}

bool DotaGcCoordinator::HandleGameServerInfoRequest(const gc::GcDecodedPacket &packet)
{
    const auto *body = reinterpret_cast<const uint8 *>(packet.body.data());
    const size_t body_size = packet.body.size();

    uint32 public_ip = 0;
    uint32 private_ip = 0;
    uint32 tv_port = 0;
    GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 1u), public_ip);
    GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), private_ip);
    GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 4u), tv_port);

    uint64 tv_secret_code = 0;
    GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 18u), tv_secret_code);

    DotaLobbyState lobby = CurrentLobby();
    uint32 connect_ip = 0;
    if (lobby.lan) {
        connect_ip = ResolvePreferredLanServerIp(private_ip, public_ip);
    } else if (!GBE_IsPoisonDotaConnectIPv4(public_ip)) {
        connect_ip = public_ip;
    } else if (!GBE_IsPoisonDotaConnectIPv4(private_ip)) {
        connect_ip = private_ip;
    }
    const std::string runtime_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(connect_ip);
    if (lobby.active && lobby.lobby_id != 0) {
        lobby = MutateAuthoritativeLobby("4508_game_server_info", [&](DotaLobbyState &s) {
            if (!runtime_connect.empty() && runtime_connect != s.connect) {
                if (ShouldLockActiveMatchConnectEndpoint(s)) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_SYNC",
                        "preserving active match connect endpoint=%s ignoring 4508 candidate=%s (public=%s private=%s state=%u game_state=%u)",
                        s.connect.c_str(),
                        runtime_connect.c_str(),
                        GBE_FormatIPv4(public_ip).c_str(),
                        GBE_FormatIPv4(private_ip).c_str(),
                        s.state,
                        s.game_state);
                } else {
                    s.connect = runtime_connect;
                }
            }
            if (tv_secret_code != 0)
                s.tv_secret_code = tv_secret_code;
            if (tv_port != 0)
                s.tv_port = tv_port;
        }, /*allow_client_override=*/false, /*publish_server_lan_kv=*/false);
    }

    TrySyncLobbyServerIdFromGameServer("4508_game_server_info");
    if (lobby.active && lobby.lobby_id != 0) {
        PublishPracticeLobbyMetadata("4508_game_server_info");
    }

    lobby = CurrentLobby();
    if (HasLaunchServerSetupSync(lobby))
        MarkLaunchPhase(GBE_kDotaLaunchPhaseSetupSynced, "4508_game_server_info");

    lobby = CurrentLobby();
    if (lobby.state == 1u && lobby.game_state == 0u && HasLaunchServerSetupSync(lobby)) {
        (void)TryAdvanceLaunchToRun("runtime packet after 4508", packet.inner_emsg, packet.source_job_id, "4508_launch_run");
    }

    return true;
}

bool DotaGcCoordinator::HandleDonorTemplateReplayRequest(const gc::GcDecodedPacket &packet)
{
    const uint8 *template_bytes = nullptr;
    size_t template_size = 0;
    const char *template_hex = nullptr;
    uint32 response_emsg = 0;
    const char *response_note = "";

    switch (packet.inner_emsg) {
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
        default:
            return false;
    }

    std::string decoded_template;
    if (template_hex != nullptr) {
        if (!gc::DecodeHexString(template_hex, decoded_template))
            return true;
        template_bytes = reinterpret_cast<const uint8 *>(decoded_template.data());
        template_size = decoded_template.size();
    }

    std::string response_message;
    if (!GBE_BuildDotaDirectReplayMessage(
            template_bytes,
            template_size,
            LocalAccountId(),
            LocalSteamId64(),
            false,
            false,
            packet.has_source_job,
            packet.source_job_id,
            packet.inner_emsg,
            response_emsg,
            packet.body.size(),
            response_note,
            response_message)) {
        return true;
    }

    SendGcPacket(packet.delivery, response_emsg, response_message);

    if (packet.inner_emsg == 8676) {
        std::string followup_message;
        if (GBE_BuildDotaDirectReplayMessage(
                GBE_kDota8678Template,
                sizeof(GBE_kDota8678Template),
                LocalAccountId(),
                LocalSteamId64(),
                false,
                false,
                false,
                0,
                packet.inner_emsg,
                8678u,
                packet.body.size(),
                "8676 followup 8678",
                followup_message)) {
            SendGcPacket(packet.delivery, 8678u, followup_message);
        }
    }

    return true;
}

const gc::GcMessageRouter<DotaGcCoordinator> &DotaGcCoordinator::UnifiedRouter()
{
    static const gc::GcMessageRouter<DotaGcCoordinator> router = []() {
        gc::GcMessageRouter<DotaGcCoordinator> r;

        // 1. Chat Channels & Broadcast Slots
        r.Register(GBE_kDotaJoinChatChannel, "JoinChatChannel(7009)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleJoinChatChannelRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaLeaveChatChannel, "LeaveChatChannel(7272)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLeaveChatChannelRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaChatMessage, "ChatMessage(7273)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleChatMessageRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbyJoinBroadcastChannel, "JoinBroadcastChannel(7149)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyJoinBroadcastChannelRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaLobbyUpdateBroadcastChannelInfo, "UpdateBroadcastChannelInfo(7367)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLobbyUpdateBroadcastChannelInfoRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbyCloseBroadcastChannel, "CloseBroadcastChannel(8054)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyCloseBroadcastChannelRequest(p.body, p.delivery);
        });

        // 2. Practice Lobby, Invites, Match Teardown & SourceTV Spectating
        r.Register(GBE_kDotaPracticeLobbyCreate, "PracticeLobbyCreate(7038)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            if (!p.has_source_job) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing request job for 7038 create request");
                return true;
            }
            return gc.HandlePracticeLobbyCreateRequest(p.body, p.delivery, p.source_job_id);
        });
        r.Register(GBE_kDotaLobbyList, "LobbyList(8011)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLobbyListRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaFriendPracticeLobbyListRequest, "FriendPracticeLobbyList(7111)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleFriendPracticeLobbyListRequest(p.delivery);
        });
        r.Register(GBE_kGCInviteToLobby, "InviteToLobby(4512)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleInviteToLobbyRequest(p.body, p.delivery);
        });
        r.Register(GBE_kGCLobbyInviteResponse, "LobbyInviteResponse(4513)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLobbyInviteResponseRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbyJoin, "PracticeLobbyJoin(7044)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyJoinRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaPracticeLobbyLeave, "PracticeLobbyLeave(7040)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyLeaveRequest(p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbyLaunch, "PracticeLobbyLaunch(7041)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyLaunchRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaPracticeLobbySetDetails, "PracticeLobbySetDetails(7046)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbySetDetailsRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbySetTeamSlot, "PracticeLobbySetTeamSlot(7047)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbySetTeamSlotRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaPracticeLobbyKick, "PracticeLobbyKick(7081)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyKickRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaDestroyLobbyRequest, "DestroyLobby(8246)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleDestroyLobbyRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaAbandonCurrentGame, "AbandonCurrentGame(7035)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleAbandonCurrentGameRequest(p.delivery);
        });
        r.Register(GBE_kDotaGameMatchSignOut, "GameMatchSignOut(7004)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleGameMatchSignOutRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaFindTopSourceTVGames, "FindTopSourceTVGames(8009)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleFindTopSourceTVGamesRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7073u, "SpectateFriendGame(7073)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleSpectateFriendGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7091u, "WatchGame(7091)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleWatchGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });

        // 3. Economy, Store, Cosmetics, Crates, Bundles & Gems (all unified on GcDeliveryContext)
        r.Register(GBE_kDotaAddSocket, "AddSocket(1087)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleAddSocketRequest(p);
        });
        r.Register(GBE_kDotaUnlockItemStyle, "UnlockItemStyle(2571)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleUnlockItemStyleRequest(p);
        });
        r.Register(GBE_kDotaSetItemStyle, "SetItemStyle(2577)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleSetItemStyleRequest(p);
        });
        r.Register(2569u, "EquipItems(2569)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleEquipItemsRequest(p);
        });
        r.Register(8209u, "ClaimEventAction(8209)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleClaimEventActionRequest(p);
        });
        r.Register(2510u, "StorePurchaseInit(2510)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleStorePurchaseInitRequest(p);
        });
        r.Register(1092u, "RequestCrateItems(1092)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleRequestCrateItemsRequest(p);
        });
        r.Register(1025u, "UseItemRequest(1025)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleUseItemRequest(p);
        });
        r.Register(2574u, "UnlockCrate(2574)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleUnlockCrateRequest(p);
        });
        r.Register(2576u, "UnpackBundle(2576)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleUnpackBundleRequest(p);
        });
        r.Register(8260u, "ClaimEventActionV2(8260)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleClaimEventActionV2Request(p);
        });

        // 4. Profile, Conduct, Player Resources & Match Utility Queries
        r.Register(8727u, "Profile8727", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota8728ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8728u, msg);
            return true;
        });
        r.Register(8886u, "Profile8886", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota8887ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8887u, msg);
            return true;
        });
        r.Register(7427u, "Profile7427", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota7428ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 7428u, msg);
            return true;
        });
        r.Register(8793u, "Profile8793", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota8794ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8794u, msg);
            return true;
        });
        r.Register(4523u, "Profile4523", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota4524ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 4524u, msg);
            return true;
        });
        r.Register(7534u, "Profile7534", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            const auto *b = reinterpret_cast<const uint8 *>(p.body.data());
            uint64 acct = gc.LocalAccountId();
            GBE_ExtractProtoFieldUint64(b, p.body.size(), GBE_FindProtoField(b, p.body.size(), 1u), acct);
            std::string msg;
            if (GBE_BuildDota7535ResponsePayload(static_cast<uint32>(acct), p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 7535u, msg);
            return true;
        });
        r.Register(2581u, "LookupAccountName(2581)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            gamecoordinator::dota::CMsgClientToGCLookupAccountName req_proto;
            uint32 target_acct = gc.LocalAccountId();
            if (req_proto.ParseFromArray(p.body.data(), static_cast<int>(p.body.size())) && req_proto.has_account_id()) {
                target_acct = req_proto.account_id();
            }
            const std::string resolved_name = gc.ResolveAccountPersonaName(target_acct);
            std::string msg;
            if (GBE_BuildDota2582LookupAccountNameResponsePayload(
                    target_acct, resolved_name, p.has_source_job, p.source_job_id, msg)) {
                gc.SendGcPacket(p.delivery, 2582u, msg);
            }
            return true;
        });
        r.Register(7503u, "Profile7503", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota7504ResponsePayload(gc.LocalAccountId(), p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 7504u, msg);
            return true;
        });
        r.Register(8095u, "PlayerConductScorecard(8095)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota8096ResponsePayload(gc.LocalAccountId(), p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8096u, msg);
            return true;
        });
        r.Register(8800u, "Profile8800", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDota8801ResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8801u, msg);
            return true;
        });
        r.Register(8879u, "RankRequest(8879)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            const GBE_DotaRankRequestShape shape = GBE_ParseDotaRankRequestShape(
                reinterpret_cast<const uint8 *>(p.body.data()), p.body.size());
            std::string msg;
            if (GBE_BuildDota8880ResponsePayload(shape, p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, 8880u, msg);
            return true;
        });
        r.Register(7387u, "EventProfile7387", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            const auto *b = reinterpret_cast<const uint8 *>(p.body.data());
            uint64 profile_selector = 0;
            if (!GBE_ExtractProtoFieldUint64(b, p.body.size(), GBE_FindProtoField(b, p.body.size(), 1u), profile_selector))
                return true;
            uint64 acct = gc.LocalAccountId();
            GBE_ExtractProtoFieldUint64(b, p.body.size(), GBE_FindProtoField(b, p.body.size(), 2u), acct);
            std::string msg;
            if (GBE_BuildDota7388MinimalResponsePayload(
                    static_cast<uint32>(profile_selector), static_cast<uint32>(acct),
                    p.has_source_job, p.source_job_id, msg)) {
                gc.SendGcPacket(p.delivery, 7388u, msg);
            }
            return true;
        });
        r.Register(8218u, "TipPlayer(8218)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string tip_body;
            GBE_AppendProtoVarIntField(tip_body, 1u, 0u);
            std::string msg;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8219u, p.has_source_job, p.source_job_id, tip_body, msg);
            gc.SendGcPacket(p.delivery, 8219u, msg);
            return true;
        });
        r.Register(GBE_kDotaGameMatchSignOutPermissionRequest, "SignOutPermission(7381)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(p.has_source_job, p.source_job_id, msg))
                gc.SendGcPacket(p.delivery, GBE_kDotaGameMatchSignOutPermissionResponse, msg);
            return true;
        });
        r.Register(GBE_kDotaSubmitPlayerReportV2, "SubmitPlayerReportV2(7082)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            std::string msg;
            if (GBE_BuildDotaSubmitPlayerReportResponseV2Payload(
                    reinterpret_cast<const uint8 *>(p.body.data()), p.body.size(),
                    p.has_source_job, p.source_job_id, msg)) {
                gc.SendGcPacket(p.delivery, GBE_kDotaSubmitPlayerReportResponseV2, msg);
            }
            return true;
        });
        r.Register(7450u, "BatchPlayerResources(7450)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleBatchPlayerResourcesRequest(p);
        });
        r.Register(GBE_kDotaCacheSubscriptionRefresh, "CacheSubscriptionRefresh(28)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleCacheSubscriptionRefreshRequest(p);
        });
        r.Register(GBE_kDotaLeaverDetected, "LeaverDetected(7072)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLeaverDetectedRequest(p);
        });

        // 5. Server Heartbeat, Launch Progression & Late Steam Chain
        r.Register(7034u, "ConnectedPlayers(7034)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleConnectedPlayersRequest(p);
        });
        r.Register(4506u, "GameServerInfo4506", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            const DotaLobbyState lobby = gc.CurrentLobby();
            if (lobby.state == 1u && lobby.game_state == 0u && gc.HasLaunchServerSetupSync(lobby)) {
                (void)gc.TryAdvanceLaunchToRun("runtime packet after 4506 stall recovery", p.inner_emsg, p.source_job_id, "4506_launch_run");
            }
            return true;
        });
        r.Register(GBE_kSteamTicketAuthComplete, "TicketAuthComplete(5429)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            const DotaLobbyState lobby = gc.CurrentLobby();
            if (lobby.state == 1u && lobby.game_state == 0u && gc.HasLaunchServerSetupSync(lobby)) {
                (void)gc.TryAdvanceLaunchToRun("runtime packet after 5429", p.inner_emsg, p.source_job_id, "5429_launch_run");
            }
            return true;
        });
        r.Register(8870u, "ServerRuntime8870", [](DotaGcCoordinator &, const gc::GcDecodedPacket &) {
            return true;
        });
        r.Register(4511u, "LanServerAvailable(4511)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLanServerAvailableRequest(p);
        });
        r.Register(4508u, "RelayConnectInfo(4508)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleGameServerInfoRequest(p);
        });
        r.Register(GBE_kSteamGamesPlayedWithDataBlob, "GamesPlayedWithDataBlob(5410)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &) {
            return gc.ShouldTrackPracticeLobbyLateSteamChain();
        });
        r.Register(GBE_kSteamAuthList, "SteamAuthList(5432)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &) {
            return gc.ShouldTrackPracticeLobbyLateSteamChain();
        });

        // 6. Capture Template Replays
        for (uint32 tmpl_emsg : {2536u, 2617u, 8137u, 8673u, 7197u, 8729u, 8744u, 8330u, 8676u, 8078u, 8853u, 9023u}) {
            r.Register(tmpl_emsg, "DonorTemplateReplay", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
                return gc.HandleDonorTemplateReplayRequest(p);
            });
        }

        return r;
    }();
    return router;
}

bool DotaGcCoordinator::DispatchUnifiedGcRoute(const gc::GcDecodedPacket &packet)
{
    return UnifiedRouter().Dispatch(*this, packet);
}

bool DotaGcCoordinator::HandleWrappedPostLoginRequest(const void *pubData, uint32 cubData)
{
    SyncInstanceCursors("wrapped_post_login_request");
    gc::GcDecodedPacket packet{};
    if (!gc::DecodeWrappedClientToGcPacket(LocalAppId(), LocalSteamId64(), pubData, cubData, packet))
        return false;
    return DispatchUnifiedGcRoute(packet);
}

bool DotaGcCoordinator::HandleDirectPostLoginRequest(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    SyncInstanceCursors("direct_post_login_request");
    gc::GcDecodedPacket direct_pkt{};
    if (!gc::DecodeDirectGcPacket(LocalAppId(), LocalSteamId64(), unMsgType, pubData, cubData, direct_pkt)) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed decoding direct request req=%u len=%u",
                        GBE_GC_MaskedEMsg(unMsgType), cubData);
        return false;
    }
    return DispatchUnifiedGcRoute(direct_pkt);
}

bool DotaGcCoordinator::HandleMessage(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    const uint32 masked_emsg = GBE_GC_MaskedEMsg(unMsgType);
    GBE_GC_DebugLog("GC_SEND_DOTA", "outer_emsg=%u len=%u", masked_emsg, cubData);

    SyncInstanceCursors("handle_dota_client_message");

    if (masked_emsg == GBE_kEMsgGCServerHello) {
        SyncInstanceCursors("server_hello");

        GBE_DotaServerHelloContext server_hello_context{};
        if (!GBE_ExtractDirectDotaServerHelloContext(unMsgType, pubData, cubData, server_hello_context)) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored direct ServerHello payload because parsing failed");
            return false;
        }

        GetDotaSessionHub().RecordServerHello(server_hello_context);

        if (is_server_ && (host_.has_welcome_received() || host_.has_queued_incoming_emsg(EGCBaseClientMsg::k_EMsgGCServerWelcome)))
            return true;

        std::string welcome_message;
        if (!GBE_BuildDirectDotaServerWelcome(LocalSteamId64(), LocalAppId(), server_hello_context, welcome_message))
            return true;

        host_.push_incoming_immediate(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);

        const DotaLobbyState lobby = CurrentLobby();
        if (is_server_ && lobby.active && lobby.lobby_id != 0) {
            std::string runtime_cache_message;
            if (BuildAuthoritativePracticeLobbyCacheSubscribed(lobby, lobby.owner_name, runtime_cache_message, true)) {
                RecordLobbyCacheSubscriptionState(runtime_cache_message, "server_welcome_current_cache_subscribed");
                host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
            }
        }
        return true;
    }

    if (masked_emsg != GBE_kEMsgGCClientHello && masked_emsg != GBE_kEMsgClientToGC)
        return HandleDirectPostLoginRequest(unMsgType, pubData, cubData);

    GBE_DotaHelloContext hello_context{};
    bool direct_message = false;
    if (masked_emsg == GBE_kEMsgGCClientHello) {
        direct_message = true;
        if (!GBE_ExtractDirectDotaHelloContext(unMsgType, pubData, cubData, hello_context))
            return false;
    } else if (masked_emsg == GBE_kEMsgClientToGC) {
        if (!GBE_ExtractDotaHelloContext(pubData, cubData, hello_context)) {
            return HandleWrappedPostLoginRequest(pubData, cubData);
        }
    } else {
        return false;
    }

    const uint64 steam_id = LocalSteamId64();
    const uint32 account_id = LocalAccountId();
    const uint32 app_id = LocalAppId();

    const gc::GcDeliveryContext hello_delivery = direct_message
        ? gc::GcDeliveryContext::Direct(app_id, steam_id)
        : gc::GcDeliveryContext::Wrapped(app_id, steam_id, hello_context.outer_session_field_raw);

    std::string welcome_message;
    const bool built = direct_message
        ? GBE_BuildDirectDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message)
        : GBE_BuildDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message);

    if (!built)
        return true;

    host_.push_incoming_immediate((direct_message ? GBE_kEMsgGCClientWelcome : GBE_kEMsgClientFromGC) | GBE_kProtoMask, welcome_message);
    client_welcome_queued_ = true;
    PushLoginSyncMessages(hello_delivery);
    MaybeReplayCurrentPrivateLobbySnapshot("client_welcome");
    return true;
}

} // namespace dota
} // namespace gbe
