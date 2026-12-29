/* Dota 2 Authoritative Lobby Runtime & Cross-Machine Steam_Matchmaking LAN KV Serializer */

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

// Resolve missing personas at the edge. SO and chat builders consume the
// names captured with their lobby, without calling back into Steam.
void FillMissingPersonas(DotaLobbyState &lobby)
{
    auto *sc = get_steam_client();
    if (!sc || !sc->steam_friends)
        return;
    for (auto &member : lobby.members) {
        if (!member.steam_id || (!member.name.empty() && member.name != "Lobby Host"))
            continue;
        const char *name = sc->steam_friends->GetFriendPersonaName(CSteamID(member.steam_id));
        if (name && *name && std::strcmp(name, "Unknown User") != 0)
            member.name = name;
    }
}

// Snapshot matchmaking and persona data before taking the DotaSessionHub lock.
bool ReadPracticeRoom(Steam_Matchmaking &mm, CSteamID id, const char *reason, Lobby &room)
{
    if (!mm.GetLobbySnapshot(id, room) || !lan::PracticeLobbyId(room))
        return false;
    if (mm.RepairLobbyOwnerIfMissing(id, reason))
        return mm.GetLobbySnapshot(id, room);
    return true;
}

lan::Context ReadContext(Steam_Client &sc, const Lobby &room, uint64 local_id, const std::string &local_name)
{
    lan::Context context{};
    context.local_id = local_id;
    context.local_name = local_name;
    if (sc.steam_friends) {
        for (const auto &peer : room.members()) {
            const CSteamID id((uint64)peer.id());
            if (peer.id() == local_id || !id.IsValid())
                continue;
            auto name = peer.values().find(GBE_kDotaGenericLobbyMemberNameKey);
            if (name != peer.values().end() && !name->second.empty())
                continue;
            const char *persona = sc.steam_friends->GetFriendPersonaName(id);
            if (persona && *persona && std::strcmp(persona, "Unknown User") != 0)
                context.friend_names.emplace(peer.id(), persona);
        }
    }
    return context;
}

} // namespace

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

bool DotaGcCoordinator::CaptureCurrentLobbyState(const char *reason, DotaLobbyState &snapshot, bool sync_cursors)
{
    if (sync_cursors)
        SyncInstanceCursors(reason);

    auto &hub = GetDotaSessionHub();
    uint64 revision = 0;
    DotaLobbyState current = hub.SnapshotLobby(&revision);
    if (!current.active || !current.lobby_id)
        return false;

    Steam_Client *steam_client = get_steam_client();
    Steam_Matchmaking *mm = steam_client ? steam_client->steam_matchmaking : nullptr;
    const CSteamID generic_lobby_id(current.generic_lobby_id);
    Lobby room;
    if (!mm || !generic_lobby_id.IsLobby() || !ReadPracticeRoom(*mm, generic_lobby_id, reason, room)) {
        FillMissingPersonas(current);
        snapshot = std::move(current);
        return true;
    }

    const uint64 local_steam_id = LocalSteamId64();
    bool local_process_owns_lobby = is_server_;
    if (!local_process_owns_lobby) {
        if (local_steam_id != 0 && local_steam_id == current.owner_steam_id) {
            local_process_owns_lobby = true;
        } else if (DotaGcCoordinator *peer = PeerCoordinator()) {
            local_process_owns_lobby = peer->HasActiveServerLobby(current.lobby_id);
        }
    }

    auto context = ReadContext(*steam_client, room, is_server_ ? 0ull : local_steam_id,
                               is_server_ ? std::string() : LocalPlayerName());
    context.owns_lobby = local_process_owns_lobby;
    lan::SyncActions actions;
    bool stale = false;
    auto synced = hub.TryMutateLobby(
        reason ? reason : "sync_from_matchmaking_kv", is_server_, &host_,
        [&](DotaLobbyState &s) {
            // Never apply work captured before a concurrent reset, even if IDs are reused.
            stale = hub.lobby_revision() != revision;
            if (stale || !lan::Refresh(room, context, s, actions))
                return false;
            return lan::Changes(current, s).any();
        },
        /*allow_client_override=*/!local_process_owns_lobby);
    if (stale) {
        snapshot = CurrentLobby();
        return snapshot.active && snapshot.lobby_id == current.lobby_id;
    }
    if (synced)
        OnLobbyCommitted(*synced, reason, false);

    if (actions.suppressed_owner && !owner_adoption_suppressed_logged_) {
        owner_adoption_suppressed_logged_ = true;
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignored owner change during launched LAN peer disconnect lobby=%llu",
                        static_cast<unsigned long long>(current.lobby_id));
    }
    if (actions.adopted_owner) {
        PublishPracticeLobbyMetadata(reason ? reason : "adopt_generic_owner");
    } else if (actions.publish_member) {
        PublishPracticeLobbyLocalMemberData(reason ? reason : "generic_lobby_member_sync");
    }

    snapshot = synced ? std::move(*synced) : std::move(current);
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

bool DotaGcCoordinator::MaybeNotifyPracticeLobbyMembersChanged(const char *reason)
{
    if (is_server_)
        return false;

    const DotaLobbyState before = CurrentLobby();
    if (!before.active || before.lobby_id == 0 || before.generic_lobby_id == 0 || before.state > 2u)
        return false;

    DotaLobbyState after{};
    if (!CaptureCurrentLobbyState(reason ? reason : "generic_lobby_members_changed", after, false))
        return false;

    const auto changes = lan::Changes(before, after);
    if (!changes.any())
        return false;

    std::vector<GBE_DotaLobbyMemberState> joined_members;
    for (const GBE_DotaLobbyMemberState &member : after.members) {
        if (member.steam_id == 0ull)
            continue;
        bool existed = false;
        for (const GBE_DotaLobbyMemberState &prev_m : before.members) {
            if (prev_m.steam_id == member.steam_id) {
                existed = true;
                break;
            }
        }
        if (!existed)
            joined_members.push_back(member);
    }

    if (changes.members && after.game_state == 0u) {
        last_direct_connect_callback_signature_.clear();
        private_lobby_snapshot_replayed_ = false;
    }

    bool host_has_active_server_gc = false;
    if (DotaGcCoordinator *server_peer = PeerCoordinator()) {
        host_has_active_server_gc = server_peer->HasActiveServerLobby(after.lobby_id);
    }

    if (!host_has_active_server_gc && before.state < 3u && after.state >= 3u && after.lobby_id != 0) {
        const uint64 cleaning_lobby_id = after.lobby_id;
        std::string postgame_response_26;
        if (BuildAuthoritativePracticeLobbyDetailsUpdate(after, postgame_response_26, true)) {
            host_.push_incoming_immediate(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, postgame_response_26);
        }

        ClearPracticeLobbyLaunchRichPresence();
        ResetPracticeLobbyLaunchPeripheralState();
        GetDotaSessionHub().ResetSharedLobby(reason, is_server_, static_cast<const void *>(&host_));
        last_launch_state_pushed_game_state_ = 0;

        std::string response_25;
        if (GBE_BuildDotaLobbyCacheUnsubscribedPayload(cleaning_lobby_id, response_25)) {
            host_.push_incoming_immediate(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
        }

        if (settings_ && settings_->get_lobby().ConvertToUint64() != 0)
            settings_->set_lobby(k_steamIDNil);

        return true;
    }

    const uint64 local_steam_id = LocalSteamId64();
    const bool lan_launch_active = after.lan && after.match_id != 0ull;

    std::string response_26;
    const bool sent_details_update = BuildAuthoritativePracticeLobbyDetailsUpdate(after, response_26, lan_launch_active);
    if (sent_details_update) {
        const bool peer_lan_direct_launch =
            local_steam_id != 0ull &&
            after.owner_steam_id != 0ull &&
            local_steam_id != after.owner_steam_id &&
            after.lan &&
            after.match_id != 0ull &&
            after.state == 2u &&
            after.server_id == 0ull &&
            GBE_ParseDotaPracticeLobbyConnectIPv4(GBE_GetDotaPracticeLobbyFirstConnectEndpoint(after.connect)) != 0u;
        const bool defer_owner_lan_signon_so =
            ShouldDeferLanOwnerPreHeroSelectionLobbyPush(after, local_steam_id);

        if (peer_lan_direct_launch || defer_owner_lan_signon_so) {
            ReapplyPracticeLobbyLaunchRichPresence(
                reason ? reason : (defer_owner_lan_signon_so ? "generic_lobby_owner_lan_defer_signon" : "generic_lobby_peer_lan_direct_launch"));
        } else {
            host_.push_incoming_immediate(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, response_26);
            if (changes.runtime)
                ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "generic_lobby_runtime_changed");
        }
    }

    if (after.has_chat_channel && after.chat_channel_id != 0) {
        for (const auto &joined_member : joined_members) {
            const std::string joined_name = joined_member.name.empty() ? "Lobby Member" : joined_member.name;
            std::string response_7013;
            if (GBE_BuildDotaOtherJoinedChannelPayload(after.chat_channel_id, joined_name, joined_member.steam_id, response_7013)) {
                host_.push_incoming_immediate(GBE_kDotaOtherJoinedChannel | GBE_kProtoMask, response_7013);
            }
        }

        std::string response_7010;
        if (GBE_BuildDotaJoinChatChannelResponsePayload(local_steam_id, LocalPlayerName(), after, response_7010)) {
            host_.push_incoming_immediate(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010);
        }
    }

    return sent_details_update;
}

bool DotaGcCoordinator::MaybeHandlePracticeLobbyKicked(const char *reason)
{
    if (is_server_)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0)
        return false;

    const bool after_chat_leave = std::strcmp(reason ? reason : "", "7272_leave_chat") == 0;
    if (!lobby.has_chat_channel && !after_chat_leave)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return false;

    UpdateGenericLobbyTrackingFlags(lobby.generic_lobby_id);
    const uint64 local_steam_id = LocalSteamId64();
    const std::vector<CSteamID> generic_members = steam_client->steam_matchmaking->GetLobbyMemberListSnapshot(generic_lobby_id);
    for (const CSteamID &member_id : generic_members) {
        if (member_id.ConvertToUint64() == local_steam_id) {
            seen_local_in_generic_lobby_ = true;
            kicked_suppressed_logged_ = false;
            owner_adoption_suppressed_logged_ = false;
            return false;
        }
    }

    if (!seen_local_in_generic_lobby_) {
        waiting_join_confirmation_logged_ = true;
        return false;
    }

    if (lobby.lan && lobby.state >= 2u && lobby.state < 3u && lobby.match_id != 0ull && !lobby.connect.empty()) {
        kicked_suppressed_logged_ = true;
        return false;
    }

    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby.lobby_id, response_25))
        return true;

    std::string response_7102;
    if (!GBE_BuildDotaPracticeLobbyKickedPopupPayload(response_7102))
        return true;

    host_.push_incoming_immediate(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, response_25);
    host_.push_incoming_immediate(GBE_kDotaPopup | GBE_kProtoMask, response_7102);
    ResetGcMemory("7081_kicked_from_lobby", false, false);
    return true;
}

void DotaGcCoordinator::PublishPracticeLobbyLocalMemberData(const char *reason)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0)
        return;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return;

    const uint64 local_steam_id = LocalSteamId64();
    const GBE_DotaLobbyMemberState *local_member = nullptr;
    for (const GBE_DotaLobbyMemberState &member : lobby.members) {
        if (member.steam_id == local_steam_id) {
            local_member = &member;
            break;
        }
    }
    if (!local_member)
        return;

    auto member = *local_member;
    member.name = LocalPlayerName();
    steam_client->steam_matchmaking->UpdateLobbyDataBatch(generic_lobby_id, {}, lan::EncodeMember(member));
    (void)reason;
}

void DotaGcCoordinator::PublishPracticeLobbyMetadata(const char *reason)
{
    DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0)
        return;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return;

    auto *client = steam_client->settings_client;
    if (!client || client->get_local_steam_id().ConvertToUint64() != lobby.owner_steam_id)
        return;
    const auto normalized_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    if (lobby.connect != normalized_connect || (!lobby.match_id && lobby.server_id)) {
        const uint64 zero_srv = 0;
        GetDotaSessionHub().UpdateSharedLobbyEndpoint(
            lobby.lobby_id, &normalized_connect, lobby.match_id ? nullptr : &zero_srv, reason, is_server_, &host_);
        lobby = CurrentLobby();
        if (!lobby.active || lobby.generic_lobby_id != generic_lobby_id.ConvertToUint64() ||
            client->get_local_steam_id().ConvertToUint64() != lobby.owner_steam_id)
            return;
    }
    if (lobby.owner_name.empty())
        lobby.owner_name = client->get_local_name();
    if (lobby.room_name.empty())
        lobby.room_name = "Lobby";
    GBE_DotaLobbyMemberState owner{};
    owner.team = lobby.owner_team;
    owner.slot = lobby.owner_slot;
    owner.connected = lobby.owner_connected;
    owner.hero_id = lobby.owner_hero_id;
    owner.name = lobby.owner_name;
    steam_client->steam_matchmaking->UpdateLobbyDataBatch(
        generic_lobby_id, lan::EncodeRoom(lobby), lan::EncodeMember(owner));
}

std::vector<DotaLobbyState> DotaGcCoordinator::GetGenericLobbySnapshots(const char *reason)
{
    std::vector<DotaLobbyState> snapshots;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return snapshots;

    Steam_Matchmaking *mm = steam_client->steam_matchmaking;
    mm->RefreshLobbyCallbacksForDota();

    const uint64 local_steam_id = LocalSteamId64();
    const std::string local_name = LocalPlayerName();
    for (const CSteamID &id : mm->GetLobbyListSnapshot()) {
        Lobby room;
        if (!ReadPracticeRoom(*mm, id, reason, room))
            continue;
        DotaLobbyState snapshot{};
        if (!lan::Discover(room, ReadContext(*steam_client, room, local_steam_id, local_name), snapshot))
            continue;
        if (snapshot.owner_steam_id == local_steam_id && room.owner() == local_steam_id) {
            mm->UpdateLobbyDataBatch(id, {
                {GBE_kDotaGenericLobbyOwnerSteamIdKey, std::to_string(local_steam_id)},
                {GBE_kDotaGenericLobbyOwnerAccountIdKey, std::to_string(snapshot.owner_account_id)},
                {GBE_kDotaGenericLobbyOwnerNameKey, local_name}
            }, {});
        }
        snapshots.push_back(std::move(snapshot));
    }
    return snapshots;
}

bool DotaGcCoordinator::FindGenericLobbyByDotaLobbyId(
    uint64 dota_lobby_id,
    CSteamID &generic_lobby_id,
    DotaLobbyState *lobby_snapshot,
    const char *reason)
{
    const std::vector<DotaLobbyState> snapshots = GetGenericLobbySnapshots(reason ? reason : "find_generic_by_dota_lobby_id");
    for (const DotaLobbyState &snapshot : snapshots) {
        if (snapshot.lobby_id != dota_lobby_id)
            continue;
        generic_lobby_id = CSteamID((uint64)snapshot.generic_lobby_id);
        if (lobby_snapshot)
            *lobby_snapshot = snapshot;
        return generic_lobby_id.IsLobby();
    }
    return false;
}

void DotaGcCoordinator::ResetGcMemory(const char *reason, bool leave_generic_lobby, bool clear_queued_messages)
{
    const DotaLobbyState prev_lobby = CurrentLobby();
    const DotaPostGameChannelState prev_pg = GetDotaSessionHub().GetPostGameChannel();
    const uint64 previous_lobby_id = prev_lobby.lobby_id;
    const uint64 generic_to_leave = prev_lobby.generic_lobby_id != 0 ? prev_lobby.generic_lobby_id : prev_pg.generic_lobby_id;

    ResetPracticeLobbyLaunchPeripheralState();
    ClearPracticeLobbyLaunchRichPresence();

    if (leave_generic_lobby && generic_to_leave != 0)
        LeaveGenericLobby(generic_to_leave);

    if (clear_queued_messages)
        host_.clear_message_queues();

    if (DotaGcCoordinator *peer = PeerCoordinator()) {
        peer->ResetPracticeLobbyLaunchPeripheralState();
        peer->host_showcase_equip_pushed_ = false;
        peer->private_lobby_snapshot_replayed_ = false;
        peer->last_launch_state_pushed_game_state_ = 0;
        peer->progression_.Reset();
        if (clear_queued_messages)
            peer->host().clear_message_queues();
    }

    GetDotaSessionHub().ResetSharedLobby(reason, is_server_, static_cast<const void *>(&host_));
    GetDotaSessionHub().ClearPostGameChannel();

    if (previous_lobby_id != 0 && GetDotaSessionHub().suppressed_abandon_lobby_id() != previous_lobby_id)
        ClearAbandonedLobbySuppression(previous_lobby_id, reason ? reason : "reset_gc_memory");

    UpdateGenericLobbyTrackingFlags(0);
    host_showcase_equip_pushed_ = false;
    private_lobby_snapshot_replayed_ = false;
    last_launch_state_pushed_game_state_ = 0;
    progression_.Reset();

    SyncSettingsLobbyFromGenericLobby(DotaLobbyState{}, reason ? reason : "reset_gc_memory");
    UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);
}

void DotaGcCoordinator::SyncSettingsLobbyFromGenericLobby(const DotaLobbyState &lobby, const char *reason)
{
    if (!settings_)
        return;

    CSteamID target_lobby_id = k_steamIDNil;
    if (lobby.active && lobby.generic_lobby_id != 0) {
        CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
        if (generic_lobby_id.IsLobby())
            target_lobby_id = generic_lobby_id;
    }

    if (settings_->get_lobby() == target_lobby_id)
        return;

    settings_->set_lobby(target_lobby_id);
    (void)reason;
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

void DotaGcCoordinator::PrepareLobbyForSerialization(DotaLobbyState &lobby, bool preserve_server_id) const
{
    FillMissingPersonas(lobby);
    lobby.owner_steam_id = GetLobbyOwnerSteamId(lobby);
    if (!lobby.owner_account_id)
        lobby.owner_account_id = LocalAccountId();
    lobby.connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    if (!preserve_server_id || !lobby.match_id) {
        lobby.server_id = 0;
    } else if (!lobby.server_id) {
        if (is_server_) {
            lobby.server_id = LocalSteamId64();
        } else if (lobby.owner_steam_id == LocalSteamId64()) {
            Steam_Client *client = get_steam_client();
            if (client && client->settings_server)
                lobby.server_id = client->settings_server->get_local_steam_id().ConvertToUint64();
        }
    }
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

uint64 DotaGcCoordinator::GetLobbyOwnerSteamId(const DotaLobbyState &lobby) const noexcept
{
    return lobby.owner_steam_id ? lobby.owner_steam_id : LocalSteamId64();
}

std::string DotaGcCoordinator::GetLobbyOwnerName(const DotaLobbyState &lobby) const
{
    return lobby.owner_name.empty() ? LocalPlayerName() : lobby.owner_name;
}

void DotaGcCoordinator::LeaveGenericLobby(uint64 generic_lobby_id_override)
{
    ResetPracticeLobbyLaunchPeripheralState();
    const DotaLobbyState current = CurrentLobby();
    const uint64 target_generic_id = generic_lobby_id_override != 0 ? generic_lobby_id_override : current.generic_lobby_id;
    if (target_generic_id == 0) {
        SyncSettingsLobbyFromGenericLobby(current, "leave_generic_lobby_noop");
        return;
    }

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking) {
        CSteamID generic_lobby_id((uint64)target_generic_id);
        if (generic_lobby_id.IsLobby())
            steam_client->steam_matchmaking->LeaveLobby(generic_lobby_id);
    }

    if (current.generic_lobby_id == target_generic_id) {
        const DotaLobbyState updated = MutateAuthoritativeLobby(
            "leave_generic_lobby",
            [](DotaLobbyState &s) { s.generic_lobby_id = 0; },
            /*allow_client_override=*/true,
            /*publish_server_lan_kv=*/false);
        SyncSettingsLobbyFromGenericLobby(updated, "leave_generic_lobby");
    } else {
        SyncSettingsLobbyFromGenericLobby(current, "leave_generic_lobby_override");
    }
}

bool DotaGcCoordinator::SyncGenericLobbyGameServer(const char *reason)
{
    if (!is_server_)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0 || lobby.server_id == 0)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking || !steam_client->steam_gameserver)
        return false;

    Steam_GameServer *game_server = steam_client->steam_gameserver;
    if (!game_server->BLoggedOn())
        return false;

    uint32 lobby_ip = game_server->GetPublicIP_old();
    if (lobby.lan) {
        const uint32 connect_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(lobby.connect);
        if (connect_ip != 0)
            lobby_ip = connect_ip;
        else if (network_)
            lobby_ip = network_->getOwnIP();
    }
    uint16 lobby_port = 27015u;
    {
        const std::string ep = GBE_GetDotaPracticeLobbyFirstConnectEndpoint(lobby.connect);
        const size_t colon = ep.find(':');
        if (colon != std::string::npos) {
            const unsigned long parsed_port = std::strtoul(ep.c_str() + colon + 1, nullptr, 10);
            if (parsed_port > 0ul && parsed_port <= 65535ul)
                lobby_port = static_cast<uint16>(parsed_port);
        }
    }
    CSteamID lobby_steam_id((uint64)lobby.generic_lobby_id);
    CSteamID gameserver_steam_id((uint64)lobby.server_id);
    const bool has_ip_server_id = lobby.server_id != 0ull && !gameserver_steam_id.IsValid() &&
                                 GBE_ParseDotaPracticeLobbyConnectIPv4(lobby.connect) != 0u;
    if (!lobby_steam_id.IsLobby() || (!gameserver_steam_id.IsValid() && !has_ip_server_id))
        return false;

    uint32 previous_ip = 0;
    uint16 previous_port = 0;
    CSteamID previous_server_id = k_steamIDNil;
    if (steam_client->steam_matchmaking->GetLobbyGameServer(lobby_steam_id, &previous_ip, &previous_port, &previous_server_id) &&
        previous_server_id == gameserver_steam_id && previous_ip == lobby_ip && previous_port == lobby_port) {
        return false;
    }

    steam_client->steam_matchmaking->SetLobbyGameServer(lobby_steam_id, lobby_ip, lobby_port, gameserver_steam_id);
    if (steam_client->steam_user)
        steam_client->steam_user->AdvertiseGame(gameserver_steam_id, lobby_ip, lobby_port);
    (void)reason;
    return true;
}

bool DotaGcCoordinator::TrySyncLobbyServerIdFromGameServer(const char *reason)
{
    if (!is_server_)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.match_id == 0 || lobby.server_id == 0ull)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_gameserver || !steam_client->steam_gameserver->BLoggedOn())
        return false;

    uint32 connect_server_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(lobby.connect);
    if (connect_server_ip == 0u && lobby.lan && network_)
        connect_server_ip = network_->getOwnIP();

    const uint64 derived_server_id = GBE_BuildDotaPracticeLobbyIpServerId(connect_server_ip);
    GetDotaSessionHub().UpdateSharedLobbyEndpoint(
        lobby.lobby_id, nullptr, &derived_server_id, reason, is_server_, static_cast<const void *>(&host_));

    SyncGenericLobbyGameServer(reason ? reason : "server_id_sync");
    PublishPracticeLobbyMetadata(reason ? reason : "server_id_sync");
    PushLaunchStateToClientPeer(reason ? reason : "server_id_sync");
    return true;
}

} // namespace dota
} // namespace gbe
