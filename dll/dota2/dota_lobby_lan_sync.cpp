/* Dota 2 Authoritative Lobby State Machine & Generic Steam_Matchmaking LAN KV Sync */

#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_session_hub.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <steammessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <dota/dota_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

void Steam_Game_Coordinator::GBE_ApplyQueuedLobbyState(const GC_Message &message)
{
    if (!message.apply_lobby_state)
        return;

    if (gc_profile == GC_PROFILE_DOTA2 && (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)) {
        if (gbe::dota::GetDotaSessionHub().shared_lobby().valid && gbe::dota::GetDotaSessionHub().shared_lobby().active && gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id != 0) {
            GBE_RestoreSharedDotaLobbyState("queued_state_preapply");
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "queued lobby state has no full local/shared lobby context this=%p shared_valid=%u shared_active=%u shared_lobby_id=%llu msg=%u state=%u game_state=%u",
                static_cast<void *>(this),
                gbe::dota::GetDotaSessionHub().shared_lobby().valid ? 1u : 0u,
                gbe::dota::GetDotaSessionHub().shared_lobby().active ? 1u : 0u,
                static_cast<unsigned long long>(gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id),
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

    GBE_SharedDotaLobbyState candidate{};
    candidate.valid = true;
    candidate.active = GBE_local_lobby.active;
    candidate.lobby_id = GBE_local_lobby.lobby_id;
    candidate.generic_lobby_id = GBE_local_lobby.generic_lobby_id;
    candidate.has_chat_channel = GBE_local_lobby.has_chat_channel;
    candidate.chat_channel_id = GBE_local_lobby.chat_channel_id;
    candidate.chat_channel_name = GBE_local_lobby.chat_channel_name;
    candidate.chat_channel_type = GBE_local_lobby.chat_channel_type;
    candidate.room_name = GBE_local_lobby.room_name;
    candidate.game_mode = GBE_local_lobby.game_mode;
    candidate.server_region = GBE_local_lobby.server_region;
    candidate.lan = GBE_local_lobby.lan;
    candidate.lan_host_ping_location = GBE_local_lobby.lan_host_ping_location;
    candidate.allow_cheats = GBE_local_lobby.allow_cheats;
    candidate.fill_with_bots = GBE_local_lobby.fill_with_bots;
    candidate.allow_spectating = GBE_local_lobby.allow_spectating;
    candidate.visibility = GBE_local_lobby.visibility;
    candidate.bot_difficulty_radiant = GBE_local_lobby.bot_difficulty_radiant;
    candidate.bot_difficulty_dire = GBE_local_lobby.bot_difficulty_dire;
    candidate.bot_radiant = GBE_local_lobby.bot_radiant;
    candidate.bot_dire = GBE_local_lobby.bot_dire;
    candidate.state = GBE_local_lobby.state;
    candidate.game_state = GBE_local_lobby.game_state;
    candidate.server_id = GBE_local_lobby.server_id;
    candidate.match_id = GBE_local_lobby.match_id;
    candidate.owner_steam_id = GBE_local_lobby.owner_steam_id;
    candidate.owner_account_id = GBE_local_lobby.owner_account_id;
    candidate.owner_name = GBE_local_lobby.owner_name;
    candidate.connect = GBE_local_lobby.connect;
    candidate.game_start_time = GBE_local_lobby.game_start_time;
    candidate.owner_team = GBE_local_lobby.owner_team;
    candidate.owner_slot = GBE_local_lobby.owner_slot;
    candidate.owner_hero_id = GBE_local_lobby.owner_hero_id;
    candidate.owner_connected = GBE_local_lobby.owner_connected;
    candidate.members = GBE_local_lobby.members;
    candidate.launch_phase = GBE_local_lobby.launch_phase;
    candidate.launch_4511_seen = GBE_local_lobby.launch_4511_seen;
    candidate.has_broadcast_channel = GBE_local_lobby.has_broadcast_channel;
    candidate.broadcast_channel_id = GBE_local_lobby.broadcast_channel_id;
    candidate.broadcast_country_code = GBE_local_lobby.broadcast_country_code;
    candidate.broadcast_description = GBE_local_lobby.broadcast_description;
    candidate.broadcast_language_code = GBE_local_lobby.broadcast_language_code;
    candidate.pass_key = GBE_local_lobby.pass_key;
    candidate.has_cache_version = GBE_local_lobby.has_cache_version;
    candidate.cache_version = GBE_local_lobby.cache_version;
    candidate.has_cache_service_id = GBE_local_lobby.has_cache_service_id;
    candidate.cache_service_id = GBE_local_lobby.cache_service_id;
    candidate.cache_service_list = GBE_local_lobby.cache_service_list;
    candidate.has_cache_sync_version = GBE_local_lobby.has_cache_sync_version;
    candidate.cache_sync_version = GBE_local_lobby.cache_sync_version;
    gbe::dota::GetDotaSessionHub().PublishSharedLobby(candidate, reason, is_server, static_cast<const void *>(this));

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "published shared lobby this=%p shared_lobby=%p reason=%s active=%u lobby_id=%llu generic_lobby_id=%llu match_id=%llu owner_steam_id=%llu owner_account_id=%u state=%u game_state=%u launch_phase=%s team=%u slot=%u connect=%s",
        static_cast<void *>(this),
        static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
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
        gbe::dota::GetDotaSessionHub().ResetSharedLobby(reason, is_server, static_cast<const void *>(this));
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
    {
        const uint64 zero_srv = 0ull;
        gbe::dota::GetDotaSessionHub().UpdateSharedLobbyEndpoint(
            GBE_local_lobby.lobby_id,
            &normalized_connect,
            GBE_local_lobby.match_id == 0 ? &zero_srv : nullptr,
            reason,
            is_server,
            static_cast<const void *>(this));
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
    gbe::dota::GetDotaSessionHub().ResetSharedLobby(reason, is_server, static_cast<const void *>(this));
    GBE_dota_private_lobby_snapshot_replayed = false;
    GBE_last_dota_launch_state_pushed_game_state = 0;
    GBE_pending_reset_after_cache_unsubscribed = false;
    GBE_pending_reset_after_cache_unsubscribed_lobby_id = 0;
    gbe::dota::GetDotaSessionHub().ClearNormalSignoutAfter25();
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
    if (!gbe::dota::GetDotaSessionHub().shared_lobby().valid) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "restore skipped this=%p shared_lobby=%p reason=%s valid=0",
            static_cast<void *>(this),
            static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
            reason ? reason : "unknown"
        );
        return;
    }

    if (GBE_ShouldSuppressDotaAbandonedLobby(gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "restore skipped for suppressed abandoned lobby this=%p shared_lobby=%p reason=%s lobby_id=%llu active=%u state=%u game_state=%u",
            static_cast<void *>(this),
            static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
            reason ? reason : "unknown",
            static_cast<unsigned long long>(gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id),
            gbe::dota::GetDotaSessionHub().shared_lobby().active ? 1u : 0u,
            gbe::dota::GetDotaSessionHub().shared_lobby().state,
            gbe::dota::GetDotaSessionHub().shared_lobby().game_state
        );
        return;
    }

    if (!is_server) {
        if (!gbe::dota::GetDotaSessionHub().shared_lobby().active)
            return;
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && GBE_local_lobby.lobby_id != gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id)
            return;

        if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
            // Only adopt if this GC instance belongs to a lobby member (or owner).
            // Bot/fake-player GC instances have steam_ids that are not lobby members
            // and should not adopt the shared lobby state (avoids hundreds of redundant
            // adopt cycles during post-game GC re-initialization).
            const uint64 local_sid = settings ? settings->get_local_steam_id().ConvertToUint64() : 0;
            if (local_sid != 0 && local_sid != gbe::dota::GetDotaSessionHub().shared_lobby().owner_steam_id) {
                bool is_member = false;
                for (const auto &m : gbe::dota::GetDotaSessionHub().shared_lobby().members) {
                    if (m.steam_id == local_sid) { is_member = true; break; }
                }
                if (!is_member) {
                    return;  // Not a lobby participant; skip adopt
                }
            }

            GBE_local_lobby.active = gbe::dota::GetDotaSessionHub().shared_lobby().active;
            GBE_local_lobby.lobby_id = gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id;
            GBE_local_lobby.generic_lobby_id = gbe::dota::GetDotaSessionHub().shared_lobby().generic_lobby_id;
            GBE_local_lobby.has_chat_channel = gbe::dota::GetDotaSessionHub().shared_lobby().has_chat_channel;
            GBE_local_lobby.chat_channel_id = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_id;
            GBE_local_lobby.chat_channel_name = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_name;
            GBE_local_lobby.chat_channel_type = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_type;
            GBE_local_lobby.room_name = gbe::dota::GetDotaSessionHub().shared_lobby().room_name;
            GBE_local_lobby.game_mode = gbe::dota::GetDotaSessionHub().shared_lobby().game_mode;
            GBE_local_lobby.server_region = gbe::dota::GetDotaSessionHub().shared_lobby().server_region;
            GBE_local_lobby.lan = gbe::dota::GetDotaSessionHub().shared_lobby().lan;
            GBE_local_lobby.lan_host_ping_location = gbe::dota::GetDotaSessionHub().shared_lobby().lan_host_ping_location;
            GBE_local_lobby.allow_cheats = gbe::dota::GetDotaSessionHub().shared_lobby().allow_cheats;
            GBE_local_lobby.fill_with_bots = gbe::dota::GetDotaSessionHub().shared_lobby().fill_with_bots;
            GBE_local_lobby.allow_spectating = gbe::dota::GetDotaSessionHub().shared_lobby().allow_spectating;
            GBE_local_lobby.visibility = gbe::dota::GetDotaSessionHub().shared_lobby().visibility;
            GBE_local_lobby.bot_difficulty_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_radiant;
            GBE_local_lobby.bot_difficulty_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_dire;
            GBE_local_lobby.bot_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_radiant;
            GBE_local_lobby.bot_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_dire;
            GBE_local_lobby.state = gbe::dota::GetDotaSessionHub().shared_lobby().state;
            GBE_local_lobby.game_state = gbe::dota::GetDotaSessionHub().shared_lobby().game_state;
            GBE_local_lobby.match_id = gbe::dota::GetDotaSessionHub().shared_lobby().match_id;
            GBE_local_lobby.server_id = gbe::dota::GetDotaSessionHub().shared_lobby().match_id != 0ull ? gbe::dota::GetDotaSessionHub().shared_lobby().server_id : 0ull;
            GBE_local_lobby.owner_steam_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_steam_id;
            GBE_local_lobby.owner_account_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_account_id;
            GBE_local_lobby.owner_name = gbe::dota::GetDotaSessionHub().shared_lobby().owner_name;
            GBE_local_lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(gbe::dota::GetDotaSessionHub().shared_lobby().connect);
            GBE_local_lobby.game_start_time = gbe::dota::GetDotaSessionHub().shared_lobby().game_start_time;
            GBE_local_lobby.owner_team = gbe::dota::GetDotaSessionHub().shared_lobby().owner_team;
            GBE_local_lobby.owner_slot = gbe::dota::GetDotaSessionHub().shared_lobby().owner_slot;
            GBE_local_lobby.owner_hero_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_hero_id;
            GBE_local_lobby.owner_connected = gbe::dota::GetDotaSessionHub().shared_lobby().owner_connected;
            GBE_local_lobby.members = gbe::dota::GetDotaSessionHub().shared_lobby().members;
            GBE_local_lobby.launch_phase = gbe::dota::GetDotaSessionHub().shared_lobby().launch_phase;
            GBE_local_lobby.launch_4511_seen = gbe::dota::GetDotaSessionHub().shared_lobby().launch_4511_seen;
            GBE_local_lobby.has_broadcast_channel = gbe::dota::GetDotaSessionHub().shared_lobby().has_broadcast_channel;
            GBE_local_lobby.broadcast_channel_id = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_channel_id;
            GBE_local_lobby.broadcast_country_code = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_country_code;
            GBE_local_lobby.broadcast_description = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_description;
            GBE_local_lobby.broadcast_language_code = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_language_code;
            GBE_local_lobby.pass_key = gbe::dota::GetDotaSessionHub().shared_lobby().pass_key;
            GBE_local_lobby.has_cache_version = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_version;
            GBE_local_lobby.cache_version = gbe::dota::GetDotaSessionHub().shared_lobby().cache_version;
            GBE_local_lobby.has_cache_service_id = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_service_id;
            GBE_local_lobby.cache_service_id = gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_id;
            GBE_local_lobby.cache_service_list = gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_list;
            GBE_local_lobby.has_cache_sync_version = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_sync_version;
            GBE_local_lobby.cache_sync_version = gbe::dota::GetDotaSessionHub().shared_lobby().cache_sync_version;

            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted full shared lobby on client this=%p shared_lobby=%p reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu",
                static_cast<void *>(this),
                static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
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
        if (GBE_local_lobby.generic_lobby_id != gbe::dota::GetDotaSessionHub().shared_lobby().generic_lobby_id) {
            GBE_local_lobby.generic_lobby_id = gbe::dota::GetDotaSessionHub().shared_lobby().generic_lobby_id;
            changed = true;
        }
        const uint64 previous_server_id = GBE_local_lobby.server_id;
        const std::string previous_connect = GBE_local_lobby.connect;

        if (GBE_local_lobby.server_id != 0ull && gbe::dota::GetDotaSessionHub().shared_lobby().match_id == 0ull) {
            GBE_local_lobby.server_id = 0ull;
            changed = true;
        }

        const std::string shared_connect = GBE_NormalizeDotaPracticeLobbyConnect(gbe::dota::GetDotaSessionHub().shared_lobby().connect);
        if (!shared_connect.empty() && GBE_local_lobby.connect != shared_connect) {
            GBE_local_lobby.connect = shared_connect;
            changed = true;
        }

        if (gbe::dota::GetDotaSessionHub().shared_lobby().match_id != 0 && GBE_local_lobby.match_id != gbe::dota::GetDotaSessionHub().shared_lobby().match_id) {
            GBE_local_lobby.match_id = gbe::dota::GetDotaSessionHub().shared_lobby().match_id;
            changed = true;
        }

        if (GBE_local_lobby.state != gbe::dota::GetDotaSessionHub().shared_lobby().state) {
            GBE_local_lobby.state = gbe::dota::GetDotaSessionHub().shared_lobby().state;
            changed = true;
        }

        if (GBE_local_lobby.game_state != gbe::dota::GetDotaSessionHub().shared_lobby().game_state) {
            GBE_local_lobby.game_state = gbe::dota::GetDotaSessionHub().shared_lobby().game_state;
            changed = true;
        }

        if (gbe::dota::GetDotaSessionHub().shared_lobby().game_start_time != 0 && GBE_local_lobby.game_start_time != gbe::dota::GetDotaSessionHub().shared_lobby().game_start_time) {
            GBE_local_lobby.game_start_time = gbe::dota::GetDotaSessionHub().shared_lobby().game_start_time;
            changed = true;
        }

        if (GBE_local_lobby.room_name != gbe::dota::GetDotaSessionHub().shared_lobby().room_name) {
            GBE_local_lobby.room_name = gbe::dota::GetDotaSessionHub().shared_lobby().room_name;
            changed = true;
        }

        if (GBE_local_lobby.game_mode != gbe::dota::GetDotaSessionHub().shared_lobby().game_mode) {
            GBE_local_lobby.game_mode = gbe::dota::GetDotaSessionHub().shared_lobby().game_mode;
            changed = true;
        }

        if (GBE_local_lobby.server_region != gbe::dota::GetDotaSessionHub().shared_lobby().server_region) {
            GBE_local_lobby.server_region = gbe::dota::GetDotaSessionHub().shared_lobby().server_region;
            changed = true;
        }

        if (GBE_local_lobby.lan != gbe::dota::GetDotaSessionHub().shared_lobby().lan) {
            GBE_local_lobby.lan = gbe::dota::GetDotaSessionHub().shared_lobby().lan;
            changed = true;
        }

        if (GBE_local_lobby.lan_host_ping_location != gbe::dota::GetDotaSessionHub().shared_lobby().lan_host_ping_location) {
            GBE_local_lobby.lan_host_ping_location = gbe::dota::GetDotaSessionHub().shared_lobby().lan_host_ping_location;
            changed = true;
        }

        if (GBE_local_lobby.allow_cheats != gbe::dota::GetDotaSessionHub().shared_lobby().allow_cheats) {
            GBE_local_lobby.allow_cheats = gbe::dota::GetDotaSessionHub().shared_lobby().allow_cheats;
            changed = true;
        }

        if (GBE_local_lobby.fill_with_bots != gbe::dota::GetDotaSessionHub().shared_lobby().fill_with_bots) {
            GBE_local_lobby.fill_with_bots = gbe::dota::GetDotaSessionHub().shared_lobby().fill_with_bots;
            changed = true;
        }

        if (GBE_local_lobby.allow_spectating != gbe::dota::GetDotaSessionHub().shared_lobby().allow_spectating) {
            GBE_local_lobby.allow_spectating = gbe::dota::GetDotaSessionHub().shared_lobby().allow_spectating;
            changed = true;
        }

        if (GBE_local_lobby.pass_key != gbe::dota::GetDotaSessionHub().shared_lobby().pass_key) {
            GBE_local_lobby.pass_key = gbe::dota::GetDotaSessionHub().shared_lobby().pass_key;
            changed = true;
        }

        if (GBE_local_lobby.visibility != gbe::dota::GetDotaSessionHub().shared_lobby().visibility) {
            GBE_local_lobby.visibility = gbe::dota::GetDotaSessionHub().shared_lobby().visibility;
            changed = true;
        }

        if (GBE_local_lobby.bot_difficulty_radiant != gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_radiant) {
            GBE_local_lobby.bot_difficulty_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_radiant;
            changed = true;
        }

        if (GBE_local_lobby.bot_difficulty_dire != gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_dire) {
            GBE_local_lobby.bot_difficulty_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_dire;
            changed = true;
        }

        if (GBE_local_lobby.bot_radiant != gbe::dota::GetDotaSessionHub().shared_lobby().bot_radiant) {
            GBE_local_lobby.bot_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_radiant;
            changed = true;
        }

        if (GBE_local_lobby.bot_dire != gbe::dota::GetDotaSessionHub().shared_lobby().bot_dire) {
            GBE_local_lobby.bot_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_dire;
            changed = true;
        }

        if (GBE_local_lobby.owner_connected != gbe::dota::GetDotaSessionHub().shared_lobby().owner_connected) {
            GBE_local_lobby.owner_connected = gbe::dota::GetDotaSessionHub().shared_lobby().owner_connected;
            changed = true;
        }

        if (GBE_local_lobby.launch_phase != gbe::dota::GetDotaSessionHub().shared_lobby().launch_phase) {
            GBE_local_lobby.launch_phase = gbe::dota::GetDotaSessionHub().shared_lobby().launch_phase;
            changed = true;
        }

        if (GBE_local_lobby.launch_4511_seen != gbe::dota::GetDotaSessionHub().shared_lobby().launch_4511_seen) {
            GBE_local_lobby.launch_4511_seen = gbe::dota::GetDotaSessionHub().shared_lobby().launch_4511_seen;
            changed = true;
        }

        if (GBE_local_lobby.owner_team != gbe::dota::GetDotaSessionHub().shared_lobby().owner_team) {
            GBE_local_lobby.owner_team = gbe::dota::GetDotaSessionHub().shared_lobby().owner_team;
            changed = true;
        }

        if (GBE_local_lobby.owner_slot != gbe::dota::GetDotaSessionHub().shared_lobby().owner_slot) {
            GBE_local_lobby.owner_slot = gbe::dota::GetDotaSessionHub().shared_lobby().owner_slot;
            changed = true;
        }

        if (gbe::dota::GetDotaSessionHub().shared_lobby().owner_hero_id != 0 && GBE_local_lobby.owner_hero_id != gbe::dota::GetDotaSessionHub().shared_lobby().owner_hero_id) {
            GBE_local_lobby.owner_hero_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_hero_id;
            changed = true;
        }

        if (!GBE_DotaLobbyMembersEqual(GBE_local_lobby.members, gbe::dota::GetDotaSessionHub().shared_lobby().members)) {
            GBE_local_lobby.members = gbe::dota::GetDotaSessionHub().shared_lobby().members;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_version != gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_version ||
                GBE_local_lobby.cache_version != gbe::dota::GetDotaSessionHub().shared_lobby().cache_version) {
            GBE_local_lobby.has_cache_version = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_version;
            GBE_local_lobby.cache_version = gbe::dota::GetDotaSessionHub().shared_lobby().cache_version;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_service_id != gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_service_id ||
                GBE_local_lobby.cache_service_id != gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_id) {
            GBE_local_lobby.has_cache_service_id = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_service_id;
            GBE_local_lobby.cache_service_id = gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_id;
            changed = true;
        }

        if (GBE_local_lobby.cache_service_list != gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_list) {
            GBE_local_lobby.cache_service_list = gbe::dota::GetDotaSessionHub().shared_lobby().cache_service_list;
            changed = true;
        }

        if (GBE_local_lobby.has_cache_sync_version != gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_sync_version ||
                GBE_local_lobby.cache_sync_version != gbe::dota::GetDotaSessionHub().shared_lobby().cache_sync_version) {
            GBE_local_lobby.has_cache_sync_version = gbe::dota::GetDotaSessionHub().shared_lobby().has_cache_sync_version;
            GBE_local_lobby.cache_sync_version = gbe::dota::GetDotaSessionHub().shared_lobby().cache_sync_version;
            changed = true;
        }

        if (changed) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted shared runtime on client this=%p shared_lobby=%p reason=%s lobby_id=%llu generic_lobby_id=%llu old_server_id=%llu new_server_id=%llu old_connect=%s new_connect=%s",
                static_cast<void *>(this),
                static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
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

    GBE_local_lobby.active = gbe::dota::GetDotaSessionHub().shared_lobby().active;
    GBE_local_lobby.lobby_id = gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id;
    GBE_local_lobby.generic_lobby_id = gbe::dota::GetDotaSessionHub().shared_lobby().generic_lobby_id;
    GBE_local_lobby.has_chat_channel = gbe::dota::GetDotaSessionHub().shared_lobby().has_chat_channel;
    GBE_local_lobby.chat_channel_id = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_id;
    GBE_local_lobby.chat_channel_name = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_name;
    GBE_local_lobby.chat_channel_type = gbe::dota::GetDotaSessionHub().shared_lobby().chat_channel_type;
    GBE_local_lobby.room_name = gbe::dota::GetDotaSessionHub().shared_lobby().room_name;
    GBE_local_lobby.game_mode = gbe::dota::GetDotaSessionHub().shared_lobby().game_mode;
    GBE_local_lobby.server_region = gbe::dota::GetDotaSessionHub().shared_lobby().server_region;
    GBE_local_lobby.lan = gbe::dota::GetDotaSessionHub().shared_lobby().lan;
    GBE_local_lobby.lan_host_ping_location = gbe::dota::GetDotaSessionHub().shared_lobby().lan_host_ping_location;
    GBE_local_lobby.allow_cheats = gbe::dota::GetDotaSessionHub().shared_lobby().allow_cheats;
    GBE_local_lobby.fill_with_bots = gbe::dota::GetDotaSessionHub().shared_lobby().fill_with_bots;
    GBE_local_lobby.allow_spectating = gbe::dota::GetDotaSessionHub().shared_lobby().allow_spectating;
    GBE_local_lobby.visibility = gbe::dota::GetDotaSessionHub().shared_lobby().visibility;
    GBE_local_lobby.bot_difficulty_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_radiant;
    GBE_local_lobby.bot_difficulty_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_difficulty_dire;
    GBE_local_lobby.bot_radiant = gbe::dota::GetDotaSessionHub().shared_lobby().bot_radiant;
    GBE_local_lobby.bot_dire = gbe::dota::GetDotaSessionHub().shared_lobby().bot_dire;
    GBE_local_lobby.state = gbe::dota::GetDotaSessionHub().shared_lobby().state;
    GBE_local_lobby.game_state = gbe::dota::GetDotaSessionHub().shared_lobby().game_state;
    GBE_local_lobby.match_id = gbe::dota::GetDotaSessionHub().shared_lobby().match_id;
    GBE_local_lobby.server_id = gbe::dota::GetDotaSessionHub().shared_lobby().match_id != 0ull ? gbe::dota::GetDotaSessionHub().shared_lobby().server_id : 0ull;
    GBE_local_lobby.owner_steam_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_steam_id;
    GBE_local_lobby.owner_account_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_account_id;
    GBE_local_lobby.owner_name = gbe::dota::GetDotaSessionHub().shared_lobby().owner_name;
    GBE_local_lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(gbe::dota::GetDotaSessionHub().shared_lobby().connect);
    GBE_local_lobby.game_start_time = gbe::dota::GetDotaSessionHub().shared_lobby().game_start_time;
    GBE_local_lobby.owner_team = gbe::dota::GetDotaSessionHub().shared_lobby().owner_team;
    GBE_local_lobby.owner_slot = gbe::dota::GetDotaSessionHub().shared_lobby().owner_slot;
    GBE_local_lobby.owner_hero_id = gbe::dota::GetDotaSessionHub().shared_lobby().owner_hero_id;
    GBE_local_lobby.owner_connected = gbe::dota::GetDotaSessionHub().shared_lobby().owner_connected;
    GBE_local_lobby.members = gbe::dota::GetDotaSessionHub().shared_lobby().members;
    GBE_local_lobby.launch_phase = gbe::dota::GetDotaSessionHub().shared_lobby().launch_phase;
    GBE_local_lobby.has_broadcast_channel = gbe::dota::GetDotaSessionHub().shared_lobby().has_broadcast_channel;
    GBE_local_lobby.broadcast_channel_id = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_channel_id;
    GBE_local_lobby.broadcast_country_code = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_country_code;
    GBE_local_lobby.broadcast_description = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_description;
    GBE_local_lobby.broadcast_language_code = gbe::dota::GetDotaSessionHub().shared_lobby().broadcast_language_code;
    GBE_local_lobby.pass_key = gbe::dota::GetDotaSessionHub().shared_lobby().pass_key;

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "restored shared lobby this=%p shared_lobby=%p reason=%s active=%u lobby_id=%llu generic_lobby_id=%llu match_id=%llu owner_steam_id=%llu owner_account_id=%u state=%u game_state=%u team=%u slot=%u connect=%s",
        static_cast<void *>(this),
        static_cast<const void *>(&gbe::dota::GetDotaSessionHub().shared_lobby()),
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

    if (target->GBE_ShouldSuppressDotaAbandonedLobby(gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped pushing launch state to client for suppressed abandoned lobby reason=%s target=%p lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<void *>(target),
            static_cast<unsigned long long>(gbe::dota::GetDotaSessionHub().shared_lobby().lobby_id)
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

    if (gbe::dota::GetDotaSessionHub().shared_lobby().owner_steam_id != 0)
        return gbe::dota::GetDotaSessionHub().shared_lobby().owner_steam_id;

    return settings->get_local_steam_id().ConvertToUint64();
}

uint32 Steam_Game_Coordinator::GBE_GetDotaLobbyOwnerAccountId() const
{
    if (GBE_local_lobby.owner_account_id != 0)
        return GBE_local_lobby.owner_account_id;

    if (gbe::dota::GetDotaSessionHub().shared_lobby().owner_account_id != 0)
        return gbe::dota::GetDotaSessionHub().shared_lobby().owner_account_id;

    return settings->get_local_steam_id().GetAccountID();
}

std::string Steam_Game_Coordinator::GBE_GetDotaLobbyOwnerName() const
{
    if (!GBE_local_lobby.owner_name.empty())
        return GBE_local_lobby.owner_name;

    if (!gbe::dota::GetDotaSessionHub().shared_lobby().owner_name.empty())
        return gbe::dota::GetDotaSessionHub().shared_lobby().owner_name;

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
    gbe::dota::GetDotaSessionHub().UpdateSharedLobbyEndpoint(
        GBE_local_lobby.lobby_id, nullptr, &derived_server_id, reason, is_server, static_cast<const void *>(this));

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

