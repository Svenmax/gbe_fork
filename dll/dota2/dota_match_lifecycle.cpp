// Match teardown, deferred replies and session reset.
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_lobby_kv.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <tf2/gcsdk_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

namespace gbe {
namespace dota {

bool DotaGcCoordinator::ShouldDiscardQueuedLaunchMessageForAbandon(uint32 masked_emsg) const noexcept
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

void DotaGcCoordinator::DiscardQueuedLaunchMessagesForAbandon(const char *reason)
{
    auto pred = [this](uint32 masked_emsg) {
        return ShouldDiscardQueuedLaunchMessageForAbandon(masked_emsg);
    };

    auto discard_on = [&](DotaGcCoordinator *coord) {
        if (!coord)
            return;
        const auto [removed_pending, removed_incoming] = coord->host().discard_queued_messages_if(pred);
        const auto [rem_pending, rem_incoming] = coord->host().message_queue_counts();
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Discarded queued launch messages for abandon reason=%s host=%p is_server=%u removed_pending=%zu removed_incoming=%zu remaining_pending=%zu remaining_incoming=%zu",
            reason ? reason : "unknown",
            static_cast<void *>(&coord->host()),
            coord->is_server() ? 1u : 0u,
            removed_pending,
            removed_incoming,
            rem_pending,
            rem_incoming);
    };

    discard_on(this);
    if (DotaGcCoordinator *peer = PeerCoordinator())
        discard_on(peer);
}

bool DotaGcCoordinator::ShouldSuppressAbandonedLobby(uint64 lobby_id) const noexcept
{
    return GetDotaSessionHub().IsAbandonedLobbySuppressed(lobby_id);
}

void DotaGcCoordinator::MarkAbandonedLobbySuppressed(uint64 lobby_id, const char *reason)
{
    GetDotaSessionHub().MarkAbandonedLobbySuppressed(lobby_id, reason, is_server_, static_cast<const void *>(&host_));
}

void DotaGcCoordinator::ClearAbandonedLobbySuppression(uint64 lobby_id, const char *reason)
{
    GetDotaSessionHub().ClearAbandonedLobbySuppression(lobby_id, reason, is_server_, static_cast<const void *>(&host_));
}

bool DotaGcCoordinator::HandleAbandonCurrentGameRequest(const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return true;

    const uint64 lobby_id = lobby.lobby_id;
    const uint32 lobby_state = lobby.state;
    const uint32 lobby_game_state = lobby.game_state;

    const DotaGcCoordinator *peer = PeerCoordinator();
    const bool peer_has_active_server_lobby = peer && peer->HasActiveServerLobby(lobby_id);
    if (ShouldIgnoreSpuriousLanOwnerSignonAbandon(
            lobby, is_server_, LocalSteamId64(), peer_has_active_server_lobby)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring spurious client 7035 during active local LAN host signon lobby_id=%llu state=%u game_state=%u",
            static_cast<unsigned long long>(lobby_id),
            lobby_state,
            lobby_game_state);
        return true;
    }

    const bool treat_as_current_game_disconnect =
        is_server_ &&
        lobby.owner_connected &&
        lobby_state == 2u &&
        (lobby.server_id != 0 || lobby_game_state >= 1u);

    const uint32 abandon_game_state_threshold = (delivery.wrapped || !is_server_) ? 1u : 2u;
    const bool ready_for_abandon_teardown =
        lobby_state == 2u &&
        lobby_game_state >= abandon_game_state_threshold;

    if (!ready_for_abandon_teardown) {
        if (treat_as_current_game_disconnect) {
            std::string response_25;
            if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25))
                return true;

            if (SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25, [this] {
                    ResetGcMemory("7035_disconnect_current_game_after_25", true, true);
                })) {
                MarkAbandonedLobbySuppressed(lobby_id, "7035_current_game_disconnect");
            }
            return true;
        }
        return true;
    }

    DiscardQueuedLaunchMessagesForAbandon("7035_ready_for_abandon_teardown");
    MarkAbandonedLobbySuppressed(lobby_id, "7035_ready_for_abandon_teardown");

    (void)QueuePostGameTeardown("7035_abandon_current_game", delivery, true, true, true);
    return true;
}

bool DotaGcCoordinator::QueuePostGameTeardown(
    const char *reason,
    const gc::GcDeliveryContext &delivery,
    bool suppress_previous_chat_channel,
    bool push_cache_unsubscribed,
    bool push_postgame_join)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0)
        return true;

    if (delivery.wrapped && delivery.outer_session_field_raw.empty())
        return false;

    const uint64 steam_id = LocalSteamId64();
    const uint64 lobby_id = initial_lobby.lobby_id;
    const uint64 pre_postgame_chat_channel_id = suppress_previous_chat_channel ? initial_lobby.chat_channel_id : 0u;

    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25))
        return false;

    ResetPracticeLobbyLaunchPeripheralState();

    const uint64 postgame_channel_id = GBE_GenerateDotaPostGameChatChannelId();
    const std::string postgame_channel_name = "PostGame_" + std::to_string(lobby_id);

    const DotaLobbyState updated = MutateAuthoritativeLobby(
        reason ? reason : "postgame_teardown",
        [&](DotaLobbyState &s) {
            match::EnterPostGame(s);
            s.has_chat_channel = true;
            s.chat_channel_id = postgame_channel_id;
            s.chat_channel_name = postgame_channel_name;
            s.chat_channel_type = 18u;
            s.abandon_pre_postgame_chat_channel_id = pre_postgame_chat_channel_id;
            s.has_cache_version = false;
            s.cache_version = 0;
            s.has_cache_service_id = false;
            s.cache_service_id = 0;
            s.cache_service_list.clear();
            s.has_cache_sync_version = false;
            s.cache_sync_version = 0;
        });

    std::string response_7010_postgame;
    if (!GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
            steam_id,
            updated.chat_channel_id,
            updated.chat_channel_name,
            LocalPlayerName(),
            response_7010_postgame)) {
        return false;
    }

    if (push_cache_unsubscribed && !SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25))
        return false;

    if (push_postgame_join && !SendGcPacket(delivery, GBE_kDotaJoinChatChannelResponse, response_7010_postgame))
        return false;

    UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_PRIVATE_LOBBY", "RUN", true, false);
    return true;
}

bool DotaGcCoordinator::HandleGameMatchSignOutRequest(
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    DotaLobbyState lobby = CurrentLobby();
    const uint64 lobby_id = lobby.lobby_id;
    const uint64 match_id = lobby.match_id;
    const uint32 game_start_time = lobby.game_start_time;
    const uint32 now_ts = static_cast<uint32>(std::time(nullptr));
    const uint32 duration = (game_start_time != 0u && now_ts > game_start_time) ? (now_ts - game_start_time) : 0u;

    std::string response_7005;
    if (!GBE_BuildDotaGameMatchSignOutResponsePayload(match_id, duration, has_request_job, request_job_id, response_7005))
        return true;

    if (lobby.active && lobby.lobby_id != 0) {
        lobby = MutateAuthoritativeLobby("7004_signout_post_game", match::BeginSignout);
        SendPracticeLobbyDetailsUpdate(delivery, "7004_signout_run_post_game");
    }

    if (!SendGcPacket(delivery, GBE_kDotaGameMatchSignOutResponse, response_7005))
        return true;

    lobby = CurrentLobby();
    if (lobby.active && lobby.lobby_id != 0) {
        QueuePostGameTeardown("7004_signout_postgame", delivery, false, false, false);
        SendPracticeLobbyDetailsUpdate(delivery, "7004_signout_postgame_state");

        std::string response_25;
        if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25)) {
            SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25, [this, lobby_id] {
                FinalizeNormalSignoutAfterCacheUnsubscribed(lobby_id, "7004_signout_after_25_retrieved");
            });
        }
    }

    return true;
}

void DotaGcCoordinator::FinalizeAbandonAfterOtherLeftChannel(uint64 consumed_lobby_id, const char *reason)
{
    if (is_server_)
        return;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.abandon_postgame_active || lobby.lobby_id == 0 || lobby.lobby_id != consumed_lobby_id)
        return;

    ResetGcMemory(reason ? reason : "7014_abandon_finalize", true, false);
}

void DotaGcCoordinator::FinalizeNormalSignoutAfterCacheUnsubscribed(uint64 consumed_lobby_id, const char *reason)
{
    if (!settings_)
        return;

    const DotaLobbyState pre_reset_lobby = CurrentLobby();
    if (!pre_reset_lobby.active || pre_reset_lobby.lobby_id != consumed_lobby_id || !pre_reset_lobby.abandon_postgame_active)
        return;
    const uint64 lobby_id = consumed_lobby_id;

    // Retain postgame chat channel metadata so Client GC's closing 7272 sequence
    // can still respond 7010/7014 and leave the generic lobby cleanly.
    if (pre_reset_lobby.active && pre_reset_lobby.abandon_postgame_active &&
        pre_reset_lobby.has_chat_channel && pre_reset_lobby.chat_channel_id != 0) {
        DotaPostGameChannelState pg{};
        pg.active = true;
        pg.lobby_id = pre_reset_lobby.lobby_id;
        pg.generic_lobby_id = pre_reset_lobby.generic_lobby_id;
        pg.chat_channel_id = pre_reset_lobby.chat_channel_id;
        pg.chat_channel_name = pre_reset_lobby.chat_channel_name;
        GetDotaSessionHub().SetPostGameChannel(pg);
    }

    if (settings_->get_lobby().ConvertToUint64() != 0)
        settings_->set_lobby(k_steamIDNil);

    DotaGcCoordinator *client_target = is_server_ ? PeerCoordinator() : this;
    if (client_target && client_target != this) {
        client_target->ResetPracticeLobbyLaunchPeripheralState();
        client_target->last_launch_state_pushed_game_state_ = 0;
    }

    ResetPracticeLobbyLaunchPeripheralState();
    last_launch_state_pushed_game_state_ = 0;
    GetDotaSessionHub().ResetSharedLobby(reason, is_server_, static_cast<const void *>(&host_));

    if (client_target) {
        client_target->ClearPracticeLobbyLaunchRichPresence();
        if (client_target != this && lobby_id != 0) {
            std::string client_response_25;
            if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, client_response_25)) {
                client_target->host().push_incoming_immediate(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, client_response_25);
            }
        }
    }
}

void DotaGcCoordinator::ResetGcMemory(const char *reason, bool leave_generic_lobby, bool clear_queued_messages)
{
    const DotaLobbyState prev_lobby = CurrentLobby();
    const DotaPostGameChannelState prev_pg = GetDotaSessionHub().GetPostGameChannel();
    const uint64 previous_lobby_id = prev_lobby.lobby_id;
    const uint64 generic_to_leave = prev_lobby.generic_lobby_id != 0 ? prev_lobby.generic_lobby_id : prev_pg.generic_lobby_id;

    ClearPracticeLobbyLaunchRichPresence();

    if (leave_generic_lobby && generic_to_leave != 0)
        LeaveGenericLobby(generic_to_leave);

    if (clear_queued_messages)
        host_.clear_message_queues();

    if (DotaGcCoordinator *peer = PeerCoordinator()) {
        peer->ResetMatchTracking();
        if (clear_queued_messages)
            peer->host().clear_message_queues();
    }

    GetDotaSessionHub().ResetSharedLobby(reason, is_server_, static_cast<const void *>(&host_));
    GetDotaSessionHub().ClearPostGameChannel();

    if (previous_lobby_id != 0 && GetDotaSessionHub().suppressed_abandon_lobby_id() != previous_lobby_id)
        ClearAbandonedLobbySuppression(previous_lobby_id, reason ? reason : "reset_gc_memory");

    ResetMatchTracking();

    SyncSettingsLobbyFromGenericLobby(DotaLobbyState{}, reason ? reason : "reset_gc_memory");
    UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);
}

} // namespace dota
} // namespace gbe
