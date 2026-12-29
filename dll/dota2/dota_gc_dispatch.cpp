// Register GC routes and dispatch direct and wrapped requests.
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
        r.Register(4506u, "GameServerInfo4506", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &) {
            gc.TryQueueMatchStep(match::Step::Run, "4506_launch_run");
            return true;
        });
        r.Register(GBE_kSteamTicketAuthComplete, "TicketAuthComplete(5429)", [](DotaGcCoordinator &gc, const gc::GcDecodedPacket &) {
            gc.TryQueueMatchStep(match::Step::Run, "5429_launch_run");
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

bool DotaGcCoordinator::HandleMessage(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    const uint32 masked_emsg = GBE_GC_MaskedEMsg(unMsgType);
    GBE_GC_DebugLog("GC_SEND_DOTA", "outer_emsg=%u len=%u", masked_emsg, cubData);

    SyncInstanceCursors("handle_dota_client_message");

    if (masked_emsg == GBE_kEMsgGCServerHello) {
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
            if (BuildAuthoritativePracticeLobbyCacheSubscribed(lobby, runtime_cache_message, true)) {
                RecordLobbyCacheSubscriptionState(runtime_cache_message, "server_welcome_current_cache_subscribed");
                host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
            }
        }
        return true;
    }

    const uint64 steam_id = LocalSteamId64();
    const uint32 app_id = LocalAppId();
    const bool wrapped = masked_emsg == GBE_kEMsgClientToGC;
    GBE_DotaHelloContext hello_context{};
    if (masked_emsg == GBE_kEMsgGCClientHello) {
        if (!GBE_ExtractDirectDotaHelloContext(unMsgType, pubData, cubData, hello_context))
            return false;
    } else if (!wrapped || !GBE_ExtractDotaHelloContext(pubData, cubData, hello_context)) {
        gc::GcDecodedPacket packet{};
        const bool decoded = wrapped
            ? gc::DecodeWrappedClientToGcPacket(app_id, steam_id, pubData, cubData, packet)
            : gc::DecodeDirectGcPacket(app_id, steam_id, unMsgType, pubData, cubData, packet);
        if (!decoded) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "failed decoding request req=%u len=%u", masked_emsg, cubData);
            return false;
        }
        return UnifiedRouter().Dispatch(*this, packet);
    }

    const bool direct_message = !wrapped;
    const uint32 account_id = LocalAccountId();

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
