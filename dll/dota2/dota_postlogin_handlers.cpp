/* Dota 2 Login Sync, Welcome Handshake & Unified/Direct Post-Login GC Dispatch */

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
        const bool client_updated = GBE_PushDotaHeroEquippedItemUpdatesToClientGC(
            &client_gc,
            owner_id,
            owner_hero_id,
            client_items,
            safe_reason);
        if (client_updated || server_refreshed) {
            host_.request_wearable_respawn(owner_id, 0.1);
            host_.request_wearable_respawn(owner_id, 1.5);
            client_gc.request_wearable_respawn(owner_id, 0.1);
            client_gc.request_wearable_respawn(owner_id, 1.5);
            hub.MarkHostLocalWearablesRefreshed(lobby.lobby_id, owner_steam_id, owner_hero_id);
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "requested host wearable refresh (dual 1029 + client SOUpdate26): steam64=%llu hero_id=%u lobby_id=%llu source_job=%llu client_updated=%u server_refreshed=%u reason=%s",
                static_cast<unsigned long long>(owner_steam_id),
                owner_hero_id,
                static_cast<unsigned long long>(lobby.lobby_id),
                static_cast<unsigned long long>(source_job),
                client_updated ? 1u : 0u,
                server_refreshed ? 1u : 0u,
                safe_reason);
        }
    }

    return server_refreshed;
}

void DotaGcCoordinator::MaybePrimeServerWelcomeFromCache(const char *reason)
{
    if (!is_server_ || !GetDotaSessionHub().last_server_hello().valid)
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
            GetDotaSessionHub().last_server_hello(),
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
        GetDotaSessionHub().last_server_hello().active_version);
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

void DotaGcCoordinator::PushLoginSyncMessages()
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

    login_sync_sent_ = true;
    GBE_GC_DebugLog("GC_DOTA_SYNC", "queueing CacheSubscribed replay size=%zu steamid=%llu accountid=%u",
                    cache_subscribed_message.size(), static_cast<unsigned long long>(steam_id), account_id);
    host_.push_incoming_immediate(24u | GBE_kProtoMask, cache_subscribed_message);
}

bool DotaGcCoordinator::DispatchUnifiedGcRoute(const gc::GcDecodedPacket &packet)
{
    static const gc::GcMessageRouter<DotaGcCoordinator> router = []() {
        gc::GcMessageRouter<DotaGcCoordinator> r;

        r.Register(GBE_kDotaJoinChatChannel, "JoinChatChannel(7009)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleJoinChatChannelRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaLeaveChatChannel, "LeaveChatChannel(7272)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLeaveChatChannelRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaChatMessage, "ChatMessage(7273)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleChatMessageRequest(p.body, p.delivery);
        });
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
        r.Register(GBE_kDotaPracticeLobbyJoinBroadcastChannel, "JoinBroadcastChannel(7149)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyJoinBroadcastChannelRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaLobbyUpdateBroadcastChannelInfo, "UpdateBroadcastChannelInfo(7367)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleLobbyUpdateBroadcastChannelInfoRequest(p.body, p.delivery);
        });
        r.Register(GBE_kDotaPracticeLobbyCloseBroadcastChannel, "CloseBroadcastChannel(8054)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandlePracticeLobbyCloseBroadcastChannelRequest(p.body, p.delivery);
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
        r.Register(GBE_kDotaAddSocket, "AddSocket(1087)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleAddSocketRequest(reinterpret_cast<const uint8 *>(p.body.data()), p.body.size(), p.has_source_job, p.source_job_id);
        }, /*allow_direct=*/true, /*allow_wrapped=*/false);
        r.Register(GBE_kDotaFindTopSourceTVGames, "FindTopSourceTVGames(8009)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleFindTopSourceTVGamesRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7073u, "SpectateFriendGame(7073)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleSpectateFriendGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7091u, "WatchGame(7091)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &p) {
            return gc.HandleWatchGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        return r;
    }();
    return router.Dispatch(*this, packet);
}

bool DotaGcCoordinator::HandleWrappedPostLoginRequest(const void *pubData, uint32 cubData)
{
    gc::GcDecodedPacket packet{};
    if (!gc::DecodeWrappedClientToGcPacket(LocalAppId(), LocalSteamId64(), pubData, cubData, packet))
        return false;
    return DispatchUnifiedGcRoute(packet);
}

bool DotaGcCoordinator::HandleDirectPostLoginRequest(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    SyncInstanceCursors("direct_post_login_request");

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
        gc::GcDecodedPacket direct_pkt{};
        direct_pkt.valid = true;
        direct_pkt.inner_emsg = request_emsg;
        direct_pkt.has_source_job = has_source_job;
        direct_pkt.source_job_id = source_job;
        direct_pkt.body.assign(reinterpret_cast<const char *>(body), body_size);
        direct_pkt.delivery = DirectDelivery();

        if (DispatchUnifiedGcRoute(direct_pkt))
            return true;
    }

    if (HandleDirectEconRequest(request_emsg, body, body_size, has_source_job, source_job))
        return true;

    auto send_built_direct = [&](uint32 resp_emsg, const std::string &payload) -> bool {
        host_.push_incoming_immediate(resp_emsg | GBE_kProtoMask, payload);
        return true;
    };

    if (request_emsg == 8727) {
        std::string response_message;
        if (GBE_BuildDota8728ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(8728u, response_message);
        return true;
    }
    if (request_emsg == 8886) {
        std::string response_message;
        if (GBE_BuildDota8887ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(8887u, response_message);
        return true;
    }
    if (request_emsg == 7427) {
        std::string response_message;
        if (GBE_BuildDota7428ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(7428u, response_message);
        return true;
    }
    if (request_emsg == 8793) {
        std::string response_message;
        if (GBE_BuildDota8794ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(8794u, response_message);
        return true;
    }
    if (request_emsg == 4523) {
        std::string response_message;
        if (GBE_BuildDota4524ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(4524u, response_message);
        return true;
    }
    if (request_emsg == 7534) {
        uint64 account_id_field = LocalAccountId();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);
        std::string response_message;
        if (GBE_BuildDota7535ResponsePayload(static_cast<uint32>(account_id_field), has_source_job, source_job, response_message))
            send_built_direct(7535u, response_message);
        return true;
    }
    if (request_emsg == 2581) {
        uint64 account_id_field = LocalAccountId();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);
        std::string response_message;
        if (GBE_BuildDota2582LookupAccountNameResponsePayload(
                static_cast<uint32>(account_id_field), LocalPlayerName(), has_source_job, source_job, response_message)) {
            send_built_direct(2582u, response_message);
        }
        return true;
    }
    if (request_emsg == 7503) {
        (void)GBE_ParseDotaEmptyRequestShape(body, body_size);
        std::string response_message;
        if (GBE_BuildDota7504ResponsePayload(LocalAccountId(), has_source_job, source_job, response_message))
            send_built_direct(7504u, response_message);
        return true;
    }
    if (request_emsg == 8095) {
        (void)GBE_ParseDotaEmptyRequestShape(body, body_size);
        std::string response_message;
        if (GBE_BuildDota8096ResponsePayload(LocalAccountId(), has_source_job, source_job, response_message))
            send_built_direct(8096u, response_message);
        return true;
    }
    if (request_emsg == 8800) {
        (void)GBE_ParseDotaEmptyRequestShape(body, body_size);
        std::string response_message;
        if (GBE_BuildDota8801ResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(8801u, response_message);
        return true;
    }
    if (request_emsg == 8879) {
        const GBE_DotaRankRequestShape request_shape = GBE_ParseDotaRankRequestShape(body, body_size);
        std::string response_message;
        if (GBE_BuildDota8880ResponsePayload(request_shape, has_source_job, source_job, response_message))
            send_built_direct(8880u, response_message);
        return true;
    }

    if (request_emsg == 7450) {
        std::vector<uint32> account_ids;
        if (!GBE_ExtractProtoPackedUint32Field(body, body_size, GBE_FindProtoField(body, body_size, 1), account_ids) || account_ids.empty())
            account_ids.push_back(LocalAccountId());

        std::string response_message;
        if (!GBE_BuildDota7451BatchPlayerResourcesResponsePayload(account_ids, has_source_job, source_job, response_message))
            return true;

        host_.push_incoming_immediate(7451u | GBE_kProtoMask, response_message);

        if (is_server_) {
            DotaGcCoordinator *client_dota = PeerCoordinator();
            Steam_Game_Coordinator *client_gc = client_dota ? &client_dota->host() : nullptr;

            for (uint32 target_account_id : account_ids) {
                const uint64 player_steam64 = static_cast<uint64>(target_account_id) + 76561197960265728ull;
                const CSteamID player_steam_id(player_steam64);

                std::vector<const Econ_Item *> equipped_items;
                const uint64 local_steam64 = LocalSteamId64();
                const uint64 owner_steam64 = GetLobbyOwnerSteamId();
                const bool is_host_player = (player_steam64 == local_steam64 || player_steam64 == owner_steam64);

                if (is_host_player && client_gc) {
                    for (const auto &item : client_gc->get_items()) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                } else if (host_.has_items_for_user(player_steam64)) {
                    for (const auto &item : host_.get_items_for_user(player_steam64)) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                }

                if (equipped_items.empty())
                    continue;

                std::string owner_soid;
                GBE_AppendProtoVarIntField(owner_soid, 1u, 1u);
                GBE_AppendProtoVarIntField(owner_soid, 2u, player_steam64);

                std::string subscribed_type;
                GBE_AppendProtoVarIntField(subscribed_type, 1u, 1u);
                for (const Econ_Item *item_ptr : equipped_items) {
                    const std::string serialized = client_gc
                        ? client_gc->serialize_item_to_gcprotobuf(*item_ptr, player_steam_id)
                        : host_.serialize_item_to_gcprotobuf(*item_ptr, player_steam_id);
                    GBE_AppendProtoBytesField(subscribed_type, 2u, serialized);
                }

                std::string cache_body;
                GBE_AppendProtoBytesField(cache_body, 2u, subscribed_type);
                GBE_AppendProtoFixed64Field(cache_body, 3u, 1ull);
                GBE_AppendProtoBytesField(cache_body, 4u, owner_soid);

                std::string cache_message;
                GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_body, cache_message);
                host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);
            }
        }

        return true;
    }

    if (request_emsg == 7034) {
        const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
        DotaLobbyState lobby = CurrentLobby();

        if (lobby.active && lobby.lobby_id != 0 && lobby.match_id != 0 && (lobby.server_id != 0 || !lobby.connect.empty())) {
            const uint64 owner_steam64 = GetLobbyOwnerSteamId();
            if (request_shape.has_draft_steam_id && request_shape.draft_steam_id == owner_steam64) {
                const uint32 draft_owner_slot = request_shape.has_draft_team_slot ? (request_shape.draft_team_slot + 1u) : 0u;
                if ((request_shape.has_draft_team && lobby.owner_team != request_shape.draft_team) ||
                    (draft_owner_slot != 0u && lobby.owner_slot != draft_owner_slot)) {
                    lobby = MutateAuthoritativeLobby("7034_draft_team_slot", [&](DotaLobbyState &s) {
                        if (request_shape.has_draft_team)
                            s.owner_team = request_shape.draft_team;
                        if (draft_owner_slot != 0u)
                            s.owner_slot = draft_owner_slot;
                    });
                }
            }

            if (request_shape.has_connected_steam_id &&
                request_shape.connected_steam_id == owner_steam64 &&
                request_shape.has_connected_hero_id &&
                request_shape.connected_hero_id != 0u &&
                lobby.owner_hero_id != request_shape.connected_hero_id) {
                lobby = MutateAuthoritativeLobby("7034_connected_player_hero", [&](DotaLobbyState &s) {
                    s.owner_hero_id = request_shape.connected_hero_id;
                    for (auto &member : s.members) {
                        if (member.steam_id == request_shape.connected_steam_id)
                            member.hero_id = request_shape.connected_hero_id;
                    }
                });

                if (is_server_) {
                    if (ReplayHostEquippedItemsAndRefreshWearables(owner_steam64, source_job, "7034_owner_hero_known_server", true)) {
                        if (request_shape.has_game_state && request_shape.game_state == 4u) {
                            GetDotaSessionHub().MarkHostPreGameEquipPushed(lobby.lobby_id, owner_steam64, lobby.owner_hero_id);
                        }
                    }
                }
            }

            if (request_shape.has_connected_steam_id && request_shape.connected_steam_id != 0ull) {
                if (SetLobbyMemberConnected(request_shape.connected_steam_id, true, "7034_connected_player"))
                    lobby = CurrentLobby();
            }

            if (request_shape.has_disconnected_steam_id && request_shape.disconnected_steam_id != 0ull) {
                if (SetLobbyMemberConnected(request_shape.disconnected_steam_id, false, "7034_disconnected_player"))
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
                    (void)TryQueueRuntimeLobbyDetailsUpdate("runtime AP hero_selection fallback strategy_time", request_emsg, source_job, 2u, 3u, 1.0);
                    lobby = CurrentLobby();
                }
            }

            if (!(lobby.state == 2u && lobby.game_state == 10u)) {
                (void)SendPracticeLobbyDetailsUpdate(DirectDelivery(), "7034_launch_poll");
                lobby = CurrentLobby();
            }
        }

        lobby = CurrentLobby();
        DotaGcCoordinator *client_dota = PeerCoordinator();
        const uint64 owner_steam64 = GetLobbyOwnerSteamId();

        // If Client GC 2569 already inferred owner_hero_id in DotaSessionHub before Server GC saw PLAYER_HERO,
        // ensure wearables are replayed once when Server GC polls 7034.
        if (is_server_ && lobby.active && lobby.lobby_id != 0 &&
            lobby.owner_hero_id != 0u && owner_steam64 != 0ull &&
            !GetDotaSessionHub().HasRefreshedHostLocalWearables(lobby.lobby_id, owner_steam64, lobby.owner_hero_id)) {
            (void)ReplayHostEquippedItemsAndRefreshWearables(owner_steam64, source_job, "7034_shared_owner_hero_equip_replay", false);
        }

        // Re-push host equipped items when request game_state reaches PRE_GAME (4) exactly.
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

        host_.push_incoming_immediate(7034u | GBE_kProtoMask, response_message);
        return true;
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
                host_.push_incoming_immediate(GBE_kDotaCacheSubscribedUpToDate | GBE_kProtoMask, response_message);
            }
            return true;
        }
    }

    if (request_emsg == GBE_kDotaLeaverDetected) {
        const DotaLobbyState lobby = CurrentLobby();
        if (!lobby.active || lobby.lobby_id == 0)
            return true;

        uint64 leaver_steam_id = 0ull;
        uint32 leaver_status = 0u;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), leaver_steam_id);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), leaver_status);

        if (leaver_steam_id != 0ull && leaver_status != 0u) {
            bool updated = false;
            MutateAuthoritativeLobby("7072_leaver_detected", [&](DotaLobbyState &s) {
                for (auto &member : s.members) {
                    if (member.steam_id == leaver_steam_id) {
                        if (member.leaver_status != leaver_status) {
                            member.leaver_status = leaver_status;
                            member.connected = false;
                            updated = true;
                        }
                        break;
                    }
                }
            });
            if (updated) {
                SendPracticeLobbyDetailsUpdate(DirectDelivery(), "7072_leaver_detected");
            }
        }
        return true;
    }

    if (request_emsg == GBE_kDotaGameMatchSignOutPermissionRequest) {
        std::string response_message;
        if (GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(has_source_job, source_job, response_message))
            send_built_direct(GBE_kDotaGameMatchSignOutPermissionResponse, response_message);
        return true;
    }

    if (request_emsg == GBE_kDotaSubmitPlayerReportV2) {
        std::string response_message;
        if (GBE_BuildDotaSubmitPlayerReportResponseV2Payload(body, body_size, has_source_job, source_job, response_message))
            send_built_direct(GBE_kDotaSubmitPlayerReportResponseV2, response_message);
        return true;
    }

    if (request_emsg == 4506) {
        const DotaLobbyState lobby = CurrentLobby();
        if (lobby.state == 1u && lobby.game_state == 0u && HasLaunchServerSetupSync(lobby)) {
            if (TryAdvanceLaunchToRun("runtime packet after 4506 stall recovery", request_emsg, source_job, "4506_launch_run"))
                return true;
        }
        return true;
    }

    if (request_emsg == GBE_kSteamTicketAuthComplete) {
        const DotaLobbyState lobby = CurrentLobby();
        if (lobby.state == 1u && lobby.game_state == 0u && HasLaunchServerSetupSync(lobby)) {
            if (TryAdvanceLaunchToRun("runtime packet after 5429", request_emsg, source_job, "5429_launch_run"))
                return true;
        }
        return true;
    }

    if (request_emsg == 8870)
        return true;

    if (request_emsg == 4511) {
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
        if (matches_local_lobby && callbacks_ && host_.peek_front_incoming_message(&front_emsg, &front_size)) {
            GCMessageAvailable_t data{};
            data.m_nMessageSize = front_size;
            callbacks_->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
            if (is_server_) {
                if (Steam_Client *sc = get_steam_client()) {
                    if (sc->callbacks_client && sc->callbacks_client != callbacks_ && sc->IsUserLogIn()) {
                        sc->callbacks_client->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0, true);
                    }
                }
            }
        }
        return true;
    }

    if (request_emsg == 4508) {
        uint32 public_ip = 0;
        uint32 private_ip = 0;
        uint32 tv_port = 0;
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 1u), public_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), private_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 4u), tv_port);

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
            }
        }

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
            if (TryAdvanceLaunchToRun("runtime packet after 4508", request_emsg, source_job, "4508_launch_run"))
                return true;
        }

        return true;
    }

    if ((request_emsg == GBE_kSteamGamesPlayedWithDataBlob || request_emsg == GBE_kSteamAuthList) &&
        ShouldTrackPracticeLobbyLateSteamChain()) {
        return true;
    }

    const uint8 *template_bytes = nullptr;
    size_t template_size = 0;
    const char *template_hex = nullptr;
    uint32 response_emsg = 0;
    const char *response_note = "";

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
            if (!GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), profile_selector))
                return true;
            uint64 account_id_field = LocalAccountId();
            GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 2), account_id_field);

            std::string response_message;
            if (GBE_BuildDota7388MinimalResponsePayload(
                    static_cast<uint32>(profile_selector),
                    static_cast<uint32>(account_id_field),
                    has_source_job,
                    source_job,
                    response_message)) {
                send_built_direct(7388u, response_message);
            }
            return true;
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
            std::string tip_body;
            GBE_AppendProtoVarIntField(tip_body, 1u, 0u);
            std::string tip_response;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8219u, has_source_job, source_job, tip_body, tip_response);
            send_built_direct(8219u, tip_response);
            return true;
        }
        default:
            return false;
    }

    std::string decoded_template;
    if (template_hex != nullptr) {
        if (!GBE_DecodeHexString(template_hex, decoded_template))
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
            has_source_job,
            source_job,
            request_emsg,
            response_emsg,
            body_size,
            response_note,
            response_message)) {
        return true;
    }

    send_built_direct(response_emsg, response_message);

    if (request_emsg == 8676) {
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
                request_emsg,
                8678u,
                body_size,
                "8676 followup 8678",
                followup_message)) {
            send_built_direct(8678u, followup_message);
        }
    }

    return true;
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

    std::string welcome_message;
    const uint64 steam_id = LocalSteamId64();
    const uint32 account_id = LocalAccountId();
    const uint32 app_id = LocalAppId();

    const bool built = direct_message
        ? GBE_BuildDirectDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message)
        : GBE_BuildDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message);

    if (!built)
        return true;

    host_.push_incoming_immediate((direct_message ? GBE_kEMsgGCClientWelcome : GBE_kEMsgClientFromGC) | GBE_kProtoMask, welcome_message);
    if (direct_message)
        PushLoginSyncMessages();
    return true;
}

} // namespace dota
} // namespace gbe
