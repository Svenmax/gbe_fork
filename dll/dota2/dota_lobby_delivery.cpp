// Build and deliver subscribed caches, match steps and peer notifications.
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

namespace {
bool BuildPracticeLobbyCacheSubscribedTemplateReplayImpl(
    uint64 steam_id,
    uint32 account_id,
    const DotaLobbyState &lobby,
    const std::string &player_name,
    bool rewrite_runtime_fields,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    std::string &message)
{
    if (steam_id == 0 || account_id == 0 || lobby.lobby_id == 0)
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

    if (!GBE_PatchDotaLobbyTemplateIdentifiers(message, account_id, steam_id, lobby.lobby_id))
        return false;

    DotaLobbyState effective = lobby;
    effective.owner_steam_id = steam_id;
    effective.owner_account_id = account_id;
    return GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
        message,
        effective,
        player_name,
        rewrite_runtime_fields,
        rewrite_2015,
        extra_startup_account_id);
}

} // namespace

bool DotaGcCoordinator::BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(
    const std::string &player_name,
    std::string &message)
{
    DotaLobbyState lobby{};
    if (!CaptureCurrentLobbyState("cache_template_replay", lobby))
        return false;
    return BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(lobby, player_name, message);
}

bool DotaGcCoordinator::BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(
    const DotaLobbyState &lobby,
    const std::string &player_name,
    std::string &message)
{
    const uint64 owner_steam_id = GetLobbyOwnerSteamId(lobby);
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : LocalAccountId();
    return BuildPracticeLobbyCacheSubscribedTemplateReplayImpl(
        owner_steam_id, owner_account_id, lobby, player_name, false, false, owner_account_id, message);
}

bool DotaGcCoordinator::TryQueueMatchStep(match::Step step, const char *reason)
{
    DotaLobbyState next = CurrentLobby();
    if (ShouldSuppressAbandonedLobby(next.lobby_id) || !match::ApplyStep(next, step, GetLobbyOwnerSteamId(next)))
        return false;

    std::string response;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(next, response, is_server_))
        return false;

    // Commit only after serialization succeeds. A waiting-state refresh still sends
    // the SO, but must not manufacture a new revision or republish identical metadata.
    bool refresh = false;
    auto updated = GetDotaSessionHub().TryMutateLobby(reason, is_server_, &host_, [&](DotaLobbyState &s) {
        if (s.lobby_id != next.lobby_id || s.match_id != next.match_id)
            return false;
        const bool same = s.state == next.state && s.game_state == next.game_state;
        if (!match::ApplyStep(s, step, GetLobbyOwnerSteamId(s)))
            return false;
        refresh = same;
        return !refresh;
    });
    if (!refresh && !updated)
        return false;
    if (updated)
        OnLobbyCommitted(*updated, reason, true);
    ReapplyPracticeLobbyLaunchRichPresence(reason);
    if (is_server_ && next.game_state >= 1u)
        PushLaunchStateToClientPeer(reason);
    host_.push_incoming_immediate(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response);
    return true;
}

void DotaGcCoordinator::RecordLobbyCacheSubscriptionState(const std::string &message, const char *reason)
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

    const DotaLobbyState current = CurrentLobby();
    if (current.active && current.lobby_id != 0 && protomsg.owner_soid().id() != current.lobby_id)
        return;

    MutateAuthoritativeLobby(
        reason ? reason : "record_cache_subscribed_metadata",
        [&](DotaLobbyState &s) {
            s.has_cache_version = protomsg.has_version();
            s.cache_version = protomsg.has_version() ? protomsg.version() : 0ull;
            s.has_cache_service_id = protomsg.has_service_id();
            s.cache_service_id = protomsg.has_service_id() ? protomsg.service_id() : 0u;
            s.cache_service_list.assign(protomsg.service_list().begin(), protomsg.service_list().end());
            s.has_cache_sync_version = protomsg.has_sync_version();
            s.cache_sync_version = protomsg.has_sync_version() ? protomsg.sync_version() : 0ull;
        },
        /*allow_client_override=*/false,
        /*publish_server_lan_kv=*/false);

    GBE_LogDotaSOCacheSubscribedSummary("GC_DOTA_SYNC", reason ? reason : "record_cache_subscribed_metadata", message);
}

void DotaGcCoordinator::MaybeReplayCurrentPrivateLobbySnapshot(const char *reason)
{
    if (is_server_ || !client_welcome_queued_) {
        private_lobby_snapshot_replayed_ = false;
        return;
    }

    DotaLobbyState lobby{};
    if (!CaptureCurrentLobbyState(reason ? reason : "replay_current_private_lobby_snapshot", lobby, false)) {
        private_lobby_snapshot_replayed_ = false;
        return;
    }

    if (ShouldSuppressAbandonedLobby(lobby.lobby_id)) {
        private_lobby_snapshot_replayed_ = false;
        return;
    }

    if (lobby.state != 2u || lobby.game_state < 2u) {
        private_lobby_snapshot_replayed_ = false;
        return;
    }

    if (private_lobby_snapshot_replayed_)
        return;

    private_lobby_snapshot_replayed_ = QueueLaunchSnapshot(lobby, lobby.lan && lobby.match_id, reason);
}

bool DotaGcCoordinator::QueueLaunchSnapshot(const DotaLobbyState &lobby, bool preserve_server_id, const char *reason)
{
    std::string response_24, response_26;
    if (!BuildAuthoritativePracticeLobbyCacheSubscribed(lobby, response_24, preserve_server_id) ||
        !BuildAuthoritativePracticeLobbyDetailsUpdate(lobby, response_26, preserve_server_id))
        return false;

    RecordLobbyCacheSubscriptionState(response_24, reason);
    host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
    host_.push_incoming_immediate(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_26);
    last_launch_state_pushed_game_state_ = lobby.game_state;
    ReapplyPracticeLobbyLaunchRichPresence(reason);
    return true;
}

void DotaGcCoordinator::PushLaunchStateToClientPeer(const char *reason)
{
    const DotaLobbyState current = CurrentLobby();
    if (ShouldSuppressAbandonedLobby(current.lobby_id))
        return;

    DotaGcCoordinator *target = is_server_ ? PeerCoordinator() : this;
    if (!target || target->is_server() || !target->client_welcome_queued_)
        return;

    target->SyncInstanceCursors(reason ? reason : "push_launch_state_to_client", /*force=*/true);

    DotaLobbyState lobby{};
    if (!target->CaptureCurrentLobbyState(reason ? reason : "push_launch_state_to_client", lobby, false))
        return;

    if (target->ShouldSuppressAbandonedLobby(lobby.lobby_id))
        return;

    if (lobby.state != 2u || lobby.game_state < 1u || (lobby.server_id == 0 && lobby.connect.empty()))
        return;

    if (target->last_launch_state_pushed_game_state_ >= lobby.game_state)
        return;

    const uint64 target_local_steam_id = target->LocalSteamId64();
    const bool target_owner_lan_launch =
        target_local_steam_id != 0ull &&
        lobby.owner_steam_id != 0ull &&
        target_local_steam_id == lobby.owner_steam_id &&
        lobby.lan &&
        lobby.match_id != 0ull;

    if (ShouldDeferLanOwnerPreHeroSelectionLobbyPush(lobby, target_local_steam_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "deferring pre-hero-selection CSODOTALobby push to local LAN owner client during signon reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "push_launch_state_to_client",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state);
        target->ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "push_launch_state_to_client_defer_signon");
        return;
    }

    target->QueueLaunchSnapshot(lobby, target_owner_lan_launch, reason ? reason : "push_launch_state_to_client");
}

bool DotaGcCoordinator::BuildAuthoritativePracticeLobbyCacheSubscribed(
    DotaLobbyState lobby, std::string &message, bool preserve_server_id)
{
    PrepareLobbyForSerialization(lobby, preserve_server_id);
    const std::string name = GetLobbyOwnerName(lobby);
    if (lobby.members.size() > 1) {
        const uint32 startup_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(
            lobby.owner_account_id, lobby.state, lobby.game_state);
        return GBE_BuildDotaPracticeLobbyCacheSubscribedPayload(lobby, name, startup_id, message);
    }

    if (lobby.match_id && lobby.owner_steam_id && lobby.owner_account_id &&
        GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(lobby, name, lobby.owner_account_id, message))
        return true;
    return BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(lobby, name, message);
}

bool DotaGcCoordinator::BuildAuthoritativePracticeLobbyDetailsUpdate(
    DotaLobbyState lobby, std::string &message, bool preserve_server_id)
{
    PrepareLobbyForSerialization(lobby, preserve_server_id);
    const std::string name = GetLobbyOwnerName(lobby);
    if (lobby.members.size() <= 1 && lobby.owner_steam_id && lobby.owner_account_id) {
        const uint32 startup_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(
            lobby.owner_account_id, lobby.state, lobby.game_state);
        if (GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
                GBE_kDotaOfficial032PracticeLobby26Hex, "authoritative practice lobby 26",
                lobby, name, startup_id != 0u, startup_id, message))
            return true;
    }
    return GBE_BuildDotaPracticeLobbyDetailsUpdatePayload(lobby, name, message);
}

} // namespace dota
} // namespace gbe
