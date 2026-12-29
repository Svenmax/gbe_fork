#ifndef GBE_DOTA_GC_COORDINATOR_H
#define GBE_DOTA_GC_COORDINATOR_H

#include "dll/base.h"
#include "dll/econ_item.h"
#include "gc_common/gc_wire_envelope.h"
#include "dota2/dota_session_hub.h"
#include "dota2/dota_session_state.h"

#include <chrono>
#include <string>
#include <utility>
#include <vector>

class Steam_Game_Coordinator;
class Settings;
class Networking;
class SteamCallBacks;

namespace gbe {
namespace gc {
template <typename Context>
class GcMessageRouter;
} // namespace gc
namespace dota {

// Standalone Dota 2 (AppID 570) Game Coordinator implementation.
// Owns ONLY per-instance connection/delivery/polling cursors; all business lobby state
// lives once in `DotaSessionHub` (Single Source of Truth) with zero Publish/Restore duplication,
// and all Direct / Wrapped(5452/5453) handlers unify on `gbe::gc::GcDeliveryContext`.
class DotaGcCoordinator {
public:
    DotaGcCoordinator(
        Steam_Game_Coordinator &host,
        Settings *settings,
        Networking *network,
        SteamCallBacks *callbacks,
        bool is_server);
    ~DotaGcCoordinator() = default;

    // Lifecycle & main loop hooks invoked by Steam_Game_Coordinator
    void OnInitialize();
    void OnShutdown();
    void OnRunCallbacks();
    bool HandleMessage(uint32 unMsgType, const void *pubData, uint32 cubData);
    void OnQueuedLobbyStateApplied(uint32 msg_type, uint32 lobby_state, uint32 lobby_game_state);
    void OnMessageRetrieved(uint32 msg_type, const std::string &msg_body);

    // Player connection & inventory hooks
    bool OnClientConnected(CSteamID steam_id, bool gc_initialized);
    bool OnClientDisconnected(CSteamID steam_id);
    bool OnItemsReceived(CSteamID steam_id, const std::vector<Econ_Item> &items);
    bool ShouldSuppressItemsRemoved(CSteamID steam_id) const;
    void OnInventoryResponseReceived(uint64 user_steamid, const std::vector<Econ_Item> &items);

    // Network message hooks
    bool HandleFriendMessage(Common_Message *msg);
    bool HandleSteamMessage(Common_Message *msg);
    void OnPeerLowLevelDisconnect();

    // Server welcome priming & server lobby ownership query
    void MaybePrimeServerWelcomeFromCache(const char *reason);
    bool HasActiveServerLobby(uint64 lobby_id) const;
    static const gc::GcMessageRouter<DotaGcCoordinator> &UnifiedRouter();

    bool is_server() const noexcept { return is_server_; }
    Steam_Game_Coordinator &host() noexcept { return host_; }
    const Steam_Game_Coordinator &host() const noexcept { return host_; }
    void ResetHostShowcaseEquipPushed() noexcept { host_showcase_equip_pushed_ = false; }

private:
    // Instance & peer helpers
    DotaGcCoordinator *PeerCoordinator() const noexcept;
    uint32 LocalAppId() const noexcept;
    CSteamID LocalSteamId() const noexcept;
    uint64 LocalSteamId64() const noexcept;
    uint32 LocalAccountId() const noexcept;
    std::string LocalPlayerName() const;
    gc::GcDeliveryContext DirectDelivery() const;
    gc::GcDeliveryContext ActiveClientDelivery() const;
    std::function<void()> MakeLobbyStateApplyHook(uint32 msg_type, uint32 lobby_state, uint32 lobby_game_state);
    void BroadcastEquippedItemsToGameservers(const char *reason, uint64 match_id = 0ull);
    uint32 ResolvePreferredLanServerIp(uint32 explicit_private_ip = 0u, uint32 explicit_public_ip = 0u) const;

    // Authoritative DotaSessionHub accessors & cursor synchronization
    DotaLobbyState CurrentLobby() const { return GetDotaSessionHub().SnapshotLobby(); }
    bool IsLocalParticipant(const DotaLobbyState &lobby) const noexcept;
    void UpdateGenericLobbyTrackingFlags(uint64 generic_lobby_id) noexcept;
    void SyncInstanceCursors(const char *reason, bool force = false);

    template <typename Fn>
    DotaLobbyState MutateAuthoritativeLobby(
        const char *reason,
        Fn &&mutator,
        bool allow_client_override = false,
        bool publish_server_lan_kv = true) {
        DotaLobbyState updated = GetDotaSessionHub().MutateLobby(
            reason,
            is_server_,
            static_cast<const void *>(&host_),
            std::forward<Fn>(mutator),
            allow_client_override);
        UpdateGenericLobbyTrackingFlags(updated.generic_lobby_id);
        if (is_server_ && publish_server_lan_kv && updated.active && updated.lobby_id != 0 &&
            !ShouldSuppressAbandonedLobby(updated.lobby_id)) {
            PublishPracticeLobbyMetadata(reason ? reason : "authoritative_lobby_mutation");
        }
        return updated;
    }

    // Unified outbound GC packet delivery (Direct & Wrapped 5453)
    bool SendGcPacket(
        const gc::GcDeliveryContext &delivery,
        uint32 inner_emsg,
        const std::string &inner_payload,
        bool apply_lobby_state = false,
        uint32 lobby_state = 0,
        uint32 lobby_game_state = 0);

    // Post-login, Welcome & Unified Router (dota_postlogin_handlers.cpp)
    void PushLoginSyncMessages(const gc::GcDeliveryContext *explicit_delivery = nullptr);
    bool DispatchUnifiedGcRoute(const gc::GcDecodedPacket &packet);
    bool HandleDirectPostLoginRequest(uint32 unMsgType, const void *pubData, uint32 cubData);
    bool HandleWrappedPostLoginRequest(const void *pubData, uint32 cubData);
    std::string ResolveAccountPersonaName(uint32 target_account_id) const;
    bool HandleBatchPlayerResourcesRequest(const gc::GcDecodedPacket &packet);
    bool HandleConnectedPlayersRequest(const gc::GcDecodedPacket &packet);
    bool HandleCacheSubscriptionRefreshRequest(const gc::GcDecodedPacket &packet);
    bool HandleLeaverDetectedRequest(const gc::GcDecodedPacket &packet);
    bool HandleLanServerAvailableRequest(const gc::GcDecodedPacket &packet);
    bool HandleGameServerInfoRequest(const gc::GcDecodedPacket &packet);
    bool HandleDonorTemplateReplayRequest(const gc::GcDecodedPacket &packet);
    bool ReplayHostEquippedItemsAndRefreshWearables(
        uint64 owner_steam_id,
        uint64 source_job,
        const char *reason,
        bool force_local_wearable_refresh = false);

    // Practice Lobby, Invites, Launch, Abandon/SignOut & SourceTV (dota_lobby_match_handlers.cpp)
    bool HandlePracticeLobbyCreateRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery, uint64 request_job_id);
    bool HandleLobbyListRequest(const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool HandleFriendPracticeLobbyListRequest(const gc::GcDeliveryContext &delivery);
    bool HandlePracticeLobbyJoinRequest(
        const std::string &request_body,
        const gc::GcDeliveryContext &delivery,
        bool has_request_job,
        uint64 request_job_id,
        bool send_join_response = true);
    bool HandleInviteToLobbyRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleLobbyInviteResponseRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleFriendLobbyInviteMessage(Common_Message *msg);
    bool HandleNetworkLobbyInviteMessage(Common_Message *msg);
    bool HandlePracticeLobbyLeaveRequest(const gc::GcDeliveryContext &delivery);
    bool HandlePracticeLobbyLaunchRequest(const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool SendPracticeLobbyDetailsUpdate(const gc::GcDeliveryContext &delivery, const char *reason);
    bool HandlePracticeLobbySetDetailsRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandlePracticeLobbySetTeamSlotRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool HandlePracticeLobbyKickRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleDestroyLobbyRequest(const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool HandleAbandonCurrentGameRequest(const gc::GcDeliveryContext &delivery);
    bool QueuePostGameTeardown(
        const char *reason,
        const gc::GcDeliveryContext &delivery,
        bool suppress_previous_chat_channel,
        bool push_cache_unsubscribed,
        bool push_postgame_join);
    bool HandleGameMatchSignOutRequest(const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    void FinalizeAbandonAfterOtherLeftChannel(uint64 consumed_lobby_id, const char *reason);
    void FinalizeNormalSignoutAfterCacheUnsubscribed(uint64 consumed_lobby_id, const char *reason);
    bool HandleFindTopSourceTVGamesRequest(const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool HandleSpectateFriendGameRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);
    bool HandleWatchGameRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery, bool has_request_job, uint64 request_job_id);

    // Chat Channels, Broadcast Slots & Rich Presence (dota_chat_presence.cpp)
    bool HandleJoinChatChannelRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleLeaveChatChannelRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleChatMessageRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandleNetworkChatMessage(Common_Message *msg);
    bool HandlePracticeLobbyJoinBroadcastChannelRequest(
        const std::string &request_body,
        const gc::GcDeliveryContext &delivery,
        bool has_request_job,
        uint64 request_job_id);
    bool HandleLobbyUpdateBroadcastChannelInfoRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    bool HandlePracticeLobbyCloseBroadcastChannelRequest(const std::string &request_body, const gc::GcDeliveryContext &delivery);
    void ResetPracticeLobbyLaunchPeripheralState();
    bool ShouldTrackPracticeLobbyLateSteamChain() const;
    void UpdatePracticeLobbyLaunchRichPresence(const char *status, const char *lobby_state, bool include_party, bool include_lobby = true);
    void ClearPracticeLobbyLaunchRichPresence();
    void MaybeQueuePracticeLobbyLaunchPersonaState(const char *status, const char *lobby_state, bool include_party, bool include_lobby, const char *reason);
    void MaybeQueuePracticeLobbyDirectConnectCallback(const char *reason);
    void ReapplyPracticeLobbyLaunchRichPresence(const char *reason);

    // LAN Matchmaking KV Serializer & Runtime Launch Progression (dota_lobby_lan_sync.cpp)
    bool ShouldSuppressAbandonedLobby(uint64 lobby_id) const noexcept;
    void MarkAbandonedLobbySuppressed(uint64 lobby_id, const char *reason);
    void ClearAbandonedLobbySuppression(uint64 lobby_id, const char *reason);
    bool ShouldDiscardQueuedLaunchMessageForAbandon(uint32 masked_emsg) const noexcept;
    void DiscardQueuedLaunchMessagesForAbandon(const char *reason);
    bool SetLobbyMemberConnected(uint64 steam_id, bool connected, const char *reason);
    bool ShouldHoldLanLaunchForRemoteMembers(uint32 next_game_state, uint32 *remote_count_out, uint32 *connected_remote_count_out) const;
    bool CaptureCurrentLobbyState(const char *reason, DotaLobbyState &snapshot, bool sync_cursors = true);
    bool CaptureCurrentLobbyStateWithPreviousSlots(
        const char *reason,
        const std::vector<GBE_DotaLobbyMemberState> &previous_members,
        uint64 previous_owner_steam_id,
        DotaLobbyState &snapshot);
    void MaybeReplayCurrentPrivateLobbySnapshot(const char *reason);
    bool BuildAuthoritativePracticeLobbyCacheSubscribed(const DotaLobbyState &lobby, const std::string &player_name, std::string &message, bool preserve_server_id = false);
    bool BuildAuthoritativePracticeLobbyDetailsUpdate(const DotaLobbyState &lobby, const std::string &player_name, std::string &message, bool preserve_server_id = false);
    bool BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(const DotaLobbyState &lobby, const std::string &player_name, std::string &message);
    bool BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(const std::string &player_name, std::string &message);
    bool BuildCurrentPracticeLobbyCacheSubscribedPayload(const DotaLobbyState &lobby, const std::string &player_name, std::string &message);
    bool BuildCurrentPracticeLobbyCacheSubscribedPayload(const std::string &player_name, std::string &message);
    bool BuildCurrentPracticeLobbyDetailsUpdate(const DotaLobbyState &lobby, const std::string &player_name, std::string &message);
    void PushLaunchStateToClientPeer(const char *reason);
    bool TryQueuePrelaunch021(const char *note, uint32 trigger_emsg, uint64 source_job);
    bool TryQueueRuntimeLobbyDetailsUpdate(const char *note, uint32 trigger_emsg, uint64 source_job, uint32 next_state, uint32 next_game_state, double delay = 0.0);
    bool HasLaunchServerSetupSync() const;
    bool HasLaunchServerSetupSync(const DotaLobbyState &lobby) const noexcept;
    void MarkLaunchPhase(uint32 phase, const char *reason);
    bool TryAdvanceLaunchToRun(const char *note, uint32 trigger_emsg, uint64 source_job, const char *reason);
    void RecordLobbyCacheSubscriptionState(const std::string &message, const char *reason);
    bool MaybeNotifyPracticeLobbyMembersChanged(const char *reason);
    bool MaybeHandlePracticeLobbyKicked(const char *reason);
    bool AdoptGenericLobbyOwnerIfNeeded(DotaLobbyState &lobby, const char *reason);
    void PublishPracticeLobbyLocalMemberData(const char *reason);
    void PublishPracticeLobbyMetadata(const char *reason);
    bool FindGenericLobbyByDotaLobbyId(uint64 dota_lobby_id, CSteamID &generic_lobby_id, DotaLobbyState *lobby_snapshot, const char *reason);
    std::vector<DotaLobbyState> GetGenericLobbySnapshots(const char *reason);
    void ResetGcMemory(const char *reason = nullptr, bool leave_generic_lobby = true, bool clear_queued_messages = true);
    void LeaveGenericLobby(uint64 generic_lobby_id_override = 0);
    void SyncSettingsLobbyFromGenericLobby(const DotaLobbyState &lobby, const char *reason);
    bool SyncGenericLobbyGameServer(const char *reason);
    bool TrySyncLobbyServerIdFromGameServer(const char *reason);
    uint64 GetLobbyOwnerSteamId() const;
    uint32 GetLobbyOwnerAccountId() const;
    std::string GetLobbyOwnerName() const;

    // Economy, VPK Unlock, Store, Style, Crate & Socket Handlers (dota_econ_handlers.cpp)
    bool PatchLoginCacheSubscribedInventory(std::string &message);
    bool HandleAddSocketRequest(const gc::GcDecodedPacket &packet);
    bool HandleUnlockItemStyleRequest(const gc::GcDecodedPacket &packet);
    bool HandleSetItemStyleRequest(const gc::GcDecodedPacket &packet);
    bool HandleEquipItemsRequest(const gc::GcDecodedPacket &packet);
    bool HandleStorePurchaseInitRequest(const gc::GcDecodedPacket &packet);
    bool HandleRequestCrateItemsRequest(const gc::GcDecodedPacket &packet);
    bool HandleUseItemRequest(const gc::GcDecodedPacket &packet);
    bool HandleUnlockCrateRequest(const gc::GcDecodedPacket &packet);
    bool HandleUnpackBundleRequest(const gc::GcDecodedPacket &packet);
    bool HandleClaimEventActionRequest(const gc::GcDecodedPacket &packet);
    bool HandleClaimEventActionV2Request(const gc::GcDecodedPacket &packet);

    Steam_Game_Coordinator &host_;
    Settings *settings_{};
    Networking *network_{};
    SteamCallBacks *callbacks_{};
    bool is_server_{false};

    // Per-instance connection, delivery, and polling cursors ONLY:
    bool has_last_client_delivery_{false};
    gc::GcDeliveryContext last_client_delivery_{};
    uint64 synced_lobby_revision_{0};
    uint64 tracked_generic_lobby_id_{0};
    bool login_sync_sent_{false};
    bool host_showcase_equip_pushed_{false};
    bool private_lobby_snapshot_replayed_{false};
    uint32 last_launch_state_pushed_game_state_{0};
    bool pending_reset_after_cache_unsubscribed_{false};
    uint64 pending_reset_after_cache_unsubscribed_lobby_id_{0};
    bool pending_abandon_finalize_after_7014_{false};
    uint64 pending_abandon_finalize_lobby_id_{0};
    std::string last_launch_persona_signature_;
    std::string last_direct_connect_callback_signature_;
    std::chrono::high_resolution_clock::time_point last_lobby_poll_time_{};
    bool seen_local_in_generic_lobby_{false};
    bool kicked_suppressed_logged_{false};
    bool waiting_join_confirmation_logged_{false};
    bool owner_adoption_suppressed_logged_{false};
};

} // namespace dota
} // namespace gbe

#endif // GBE_DOTA_GC_COORDINATOR_H
