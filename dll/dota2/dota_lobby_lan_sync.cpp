/* Dota 2 Authoritative Lobby Runtime & Cross-Machine Steam_Matchmaking LAN KV Serializer */

#include "dota2/dota_gc_coordinator.h"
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

    return GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
        message,
        account_id,
        steam_id,
        lobby.lobby_id,
        rewrite_runtime_fields,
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
        rewrite_2015,
        extra_startup_account_id,
        lobby.pass_key);
}

// Resolves the best known persona name for a lobby member across local settings,
// cross-machine Matchmaking KV, lobby owner metadata, and Steam_Friends peer cache.
// Returns empty string when a remote peer's name has not arrived yet so subsequent
// arrival triggers GBE_DotaLobbyMembersEqual -> details update (26).
std::string ResolveLobbyMemberPersonaName(
    Steam_Client *steam_client,
    Steam_Matchmaking *mm,
    CSteamID generic_lobby_id,
    uint64 member_steam_id,
    uint64 local_steam_id,
    const std::string &local_name,
    uint64 owner_steam_id,
    const std::string &owner_name,
    const std::string &existing_name = std::string())
{
    if (member_steam_id == 0ull)
        return std::string();

    if (local_steam_id != 0ull && member_steam_id == local_steam_id && !local_name.empty())
        return local_name;

    const CSteamID member_id((uint64)member_steam_id);
    if (mm && generic_lobby_id.IsLobby() && member_id.IsValid()) {
        const char *kv_name = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberNameKey);
        if (kv_name && kv_name[0] != '\0')
            return std::string(kv_name);
    }

    if (owner_steam_id != 0ull && member_steam_id == owner_steam_id &&
        !owner_name.empty() && owner_name != "Lobby Host") {
        return owner_name;
    }

    if (steam_client && steam_client->steam_friends && member_id.IsValid()) {
        const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(member_id);
        if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
            return std::string(friend_name);
    }

    if (!existing_name.empty() && existing_name != "Lobby Host")
        return existing_name;

    if (owner_steam_id != 0ull && member_steam_id == owner_steam_id && !owner_name.empty())
        return owner_name;

    return existing_name;
}

// Reads a standalone `DotaLobbyState` discovery snapshot from `Steam_Matchmaking` KV for `generic_lobby_id`.
bool DeserializeLobbySnapshotFromMatchmakingKv(
    Steam_Matchmaking *mm,
    CSteamID generic_lobby_id,
    uint64 local_steam_id,
    uint32 local_account_id,
    const std::string &local_name,
    const char *reason,
    DotaLobbyState &snapshot)
{
    if (!mm || !generic_lobby_id.IsLobby())
        return false;

    const char *marker = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMarkerKey);
    if (std::string(marker ? marker : "") != GBE_kDotaGenericLobbyMarkerValue)
        return false;

    const uint64 dota_lobby_id = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyDotaLobbyIdKey));
    if (dota_lobby_id == 0)
        return false;

    (void)mm->RepairLobbyOwnerIfMissing(generic_lobby_id, reason ? reason : "generic_lobby_snapshot");
    const CSteamID generic_owner_id = mm->GetLobbyOwner(generic_lobby_id);

    snapshot = DotaLobbyState{};
    snapshot.valid = true;
    snapshot.active = true;
    snapshot.lobby_id = dota_lobby_id;
    snapshot.generic_lobby_id = generic_lobby_id.ConvertToUint64();
    snapshot.owner_steam_id = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey));
    if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() != 0ull)
        snapshot.owner_steam_id = generic_owner_id.ConvertToUint64();
    snapshot.owner_account_id = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey));
    if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() == snapshot.owner_steam_id)
        snapshot.owner_account_id = generic_owner_id.GetAccountID();
    snapshot.owner_name = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
    if (generic_owner_id.IsValid() && generic_owner_id.ConvertToUint64() == local_steam_id) {
        snapshot.owner_name = local_name;
        mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey, std::to_string(snapshot.owner_steam_id).c_str());
        mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey, std::to_string(snapshot.owner_account_id).c_str());
        mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey, snapshot.owner_name.c_str());
    }
    snapshot.room_name = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey);
    snapshot.game_mode = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameModeKey));
    snapshot.server_region = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerRegionKey));
    snapshot.state = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey));
    snapshot.game_state = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey));
    snapshot.match_id = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey));
    snapshot.server_id = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey));
    snapshot.connect = GBE_NormalizeDotaPracticeLobbyConnect(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey));
    snapshot.game_start_time = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey));
    if (snapshot.state == 0u)
        snapshot.state = 1u;
    snapshot.lan = true;
    snapshot.lan_host_ping_location = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyLanPingKey);
    snapshot.pass_key = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyPassKeyKey);
    snapshot.allow_cheats = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey)) != 0u;
    snapshot.fill_with_bots = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey)) != 0u;
    snapshot.allow_spectating = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey)) != 0u;
    snapshot.visibility = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey));
    snapshot.bot_difficulty_radiant = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey));
    snapshot.bot_difficulty_dire = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey));
    snapshot.bot_radiant = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey));
    snapshot.bot_dire = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey));
    snapshot.owner_team = GBE_kDotaTeamGoodGuys;
    snapshot.owner_slot = 1u;
    snapshot.owner_connected = false;

    Steam_Client *steam_client = get_steam_client();
    const std::vector<CSteamID> generic_members = mm->GetLobbyMemberListSnapshot(generic_lobby_id);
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
        member.name = ResolveLobbyMemberPersonaName(
            steam_client,
            mm,
            generic_lobby_id,
            member.steam_id,
            local_steam_id,
            local_name,
            snapshot.owner_steam_id,
            snapshot.owner_name);
        if (snapshot.owner_steam_id != 0ull && member.steam_id == snapshot.owner_steam_id) {
            if (snapshot.owner_name.empty() && !member.name.empty())
                snapshot.owner_name = member.name;
            member.account_id = snapshot.owner_account_id != 0u ? snapshot.owner_account_id : member.account_id;
            const char *owner_team_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
            member.team = (owner_team_raw && owner_team_raw[0] != '\0') ? GBE_ParseUint32OrZero(owner_team_raw) : snapshot.owner_team;
            snapshot.owner_team = member.team;
            const char *owner_slot_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey);
            member.slot = (owner_slot_raw && owner_slot_raw[0] != '\0') ? GBE_ParseUint32OrZero(owner_slot_raw) : snapshot.owner_slot;
            snapshot.owner_slot = member.slot;
            member.hero_id = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
            member.connected = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
            snapshot.owner_hero_id = member.hero_id;
            snapshot.owner_connected = member.connected;
        } else {
            const char *member_team_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
            member.team = (member_team_raw && member_team_raw[0] != '\0') ? GBE_ParseUint32OrZero(member_team_raw) : GBE_kDotaTeamPlayerPool;
            member.slot = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey));
            member.hero_id = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
            member.connected = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
        }
        GBE_UpsertDotaLobbyMember(snapshot.members, member);
    }

    if (snapshot.owner_account_id == 0)
        snapshot.owner_account_id = local_account_id;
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
    owner.name = snapshot.owner_name;
    if (owner_in_generic_members || generic_members.empty())
        GBE_UpsertDotaLobbyMember(snapshot.members, owner);

    snapshot.tv_secret_code = GBE_ParseUint64OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvSecretCodeKey));
    snapshot.tv_port = GBE_ParseUint32OrZero(mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvPortKey));
    return true;
}

} // namespace

void DotaGcCoordinator::OnQueuedLobbyStateApplied(uint32 msg_type, uint32 lobby_state, uint32 lobby_game_state)
{
    DotaLobbyState updated = MutateAuthoritativeLobby("queued_state", [&](DotaLobbyState &s) {
        s.state = lobby_state;
        s.game_state = lobby_game_state;

        if (s.state == 1u && s.game_state == 0u && HasLaunchServerSetupSync(s)) {
            if (s.launch_phase < GBE_kDotaLaunchPhaseSetupSynced)
                s.launch_phase = GBE_kDotaLaunchPhaseSetupSynced;
        } else if (s.state == 2u && s.game_state == 0u) {
            if (s.launch_phase < GBE_kDotaLaunchPhaseRunQueued)
                s.launch_phase = GBE_kDotaLaunchPhaseRunQueued;
        }
    });

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Applied queued state=%u game_state=%u launch_phase=%s msg=%u active=%u lobby_id=%llu server_id=%llu",
        updated.state,
        updated.game_state,
        GBE_DescribeDotaLaunchPhase(updated.launch_phase),
        GBE_GC_MaskedEMsg(msg_type),
        updated.active ? 1u : 0u,
        static_cast<unsigned long long>(updated.lobby_id),
        static_cast<unsigned long long>(updated.server_id));

    ReapplyPracticeLobbyLaunchRichPresence("queued_state");

    if (is_server_ && updated.state == 2u && updated.game_state >= 1u) {
        PushLaunchStateToClientPeer("queued_state");
    }
}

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
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GetLobbyOwnerAccountId();
    return BuildPracticeLobbyCacheSubscribedTemplateReplayImpl(
        owner_steam_id, owner_account_id, lobby, player_name, false, false, owner_account_id, message);
}

bool DotaGcCoordinator::BuildCurrentPracticeLobbyCacheSubscribedPayload(
    const std::string &player_name,
    std::string &message)
{
    DotaLobbyState lobby{};
    if (!CaptureCurrentLobbyState("cache_payload", lobby))
        return false;
    return BuildCurrentPracticeLobbyCacheSubscribedPayload(lobby, player_name, message);
}

bool DotaGcCoordinator::BuildCurrentPracticeLobbyCacheSubscribedPayload(
    const DotaLobbyState &lobby,
    const std::string &player_name,
    std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GetLobbyOwnerAccountId();
    if (owner_steam_id == 0 || lobby.lobby_id == 0)
        return false;

    return GBE_BuildDotaPracticeLobbyCacheSubscribedPayload(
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

bool DotaGcCoordinator::BuildCurrentPracticeLobbyDetailsUpdate(
    const DotaLobbyState &lobby,
    const std::string &player_name,
    std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GetLobbyOwnerAccountId();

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

bool DotaGcCoordinator::TryQueuePrelaunch021(const char *note, uint32 trigger_emsg, uint64 source_job)
{
    DotaLobbyState wait_for_players_lobby = CurrentLobby();
    wait_for_players_lobby.state = 2u;
    wait_for_players_lobby.game_state = 1u;

    std::string wait_for_players_message;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(wait_for_players_lobby, wait_for_players_lobby.owner_name, wait_for_players_message, is_server_))
        return false;

    host_.push_incoming_immediate(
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
        wait_for_players_lobby.game_state);
    return true;
}

bool DotaGcCoordinator::SetLobbyMemberConnected(uint64 steam_id, bool connected, const char *reason)
{
    if (steam_id == 0ull)
        return false;

    bool changed = false;
    MutateAuthoritativeLobby(reason ? reason : "set_member_connected", [&](DotaLobbyState &s) {
        if (steam_id == s.owner_steam_id && s.owner_connected != connected) {
            s.owner_connected = connected;
            changed = true;
        }

        for (GBE_DotaLobbyMemberState &member : s.members) {
            if (member.steam_id != steam_id)
                continue;
            if (member.connected != connected) {
                member.connected = connected;
                changed = true;
            }
            if (connected && member.leaver_status != 0u) {
                member.leaver_status = 0u;
                changed = true;
            }
            return;
        }

        if (connected && steam_id != s.owner_steam_id) {
            GBE_DotaLobbyMemberState member{};
            member.steam_id = steam_id;
            member.account_id = CSteamID((uint64)steam_id).GetAccountID();
            member.team = GBE_kDotaTeamPlayerPool;
            member.connected = true;
            GBE_UpsertDotaLobbyMember(s.members, member);
            changed = true;
        }
    });

    return changed;
}

bool DotaGcCoordinator::ShouldHoldLanLaunchForRemoteMembers(
    uint32 next_game_state,
    uint32 *remote_count_out,
    uint32 *connected_remote_count_out) const
{
    if (remote_count_out)
        *remote_count_out = 0u;
    if (connected_remote_count_out)
        *connected_remote_count_out = 0u;

    if (next_game_state < 2u)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.state != 2u || lobby.match_id == 0ull)
        return false;
    if (GBE_ParseDotaPracticeLobbyConnectIPv4(lobby.connect) == 0u && !lobby.lan)
        return false;

    uint32 remote_count = 0u;
    uint32 connected_remote_count = 0u;
    const uint64 owner_steam_id = GetLobbyOwnerSteamId();
    for (const GBE_DotaLobbyMemberState &member : lobby.members) {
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

bool DotaGcCoordinator::TryQueueRuntimeLobbyDetailsUpdate(
    const char *note,
    uint32 trigger_emsg,
    uint64 source_job,
    uint32 next_state,
    uint32 next_game_state,
    double delay)
{
    const DotaLobbyState current = CurrentLobby();
    if (ShouldSuppressAbandonedLobby(current.lobby_id))
        return false;

    DotaLobbyState next_lobby = current;
    next_lobby.state = next_state;
    next_lobby.game_state = next_game_state;

    auto queue_details_update = [&](DotaGcCoordinator *target) -> bool {
        if (!target)
            return false;

        std::string response_message;
        if (!target->BuildAuthoritativePracticeLobbyDetailsUpdate(next_lobby, target->GetLobbyOwnerName(), response_message, target->is_server()))
            return false;

        if (delay > 0.0) {
            target->host().push_incoming_delayed(
                GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
                response_message,
                delay,
                true,
                next_lobby.state,
                next_lobby.game_state);
        } else {
            target->host().push_incoming_immediate(
                GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
                response_message,
                true,
                next_lobby.state,
                next_lobby.game_state);
        }

        (void)trigger_emsg;
        (void)source_job;
        (void)note;
        return true;
    };

    if (!queue_details_update(this))
        return false;

    const DotaLobbyState post_queue = CurrentLobby();
    if (is_server_ && post_queue.state == 2u && post_queue.game_state >= 1u) {
        if (delay > 0.0) {
            if (DotaGcCoordinator *client_target = PeerCoordinator()) {
                if (!ShouldDeferLanOwnerPreHeroSelectionLobbyPush(next_lobby, client_target->LocalSteamId64())) {
                    queue_details_update(client_target);
                }
            }
        } else {
            PushLaunchStateToClientPeer(note ? note : "runtime_lobby_update");
        }
    }

    return true;
}

bool DotaGcCoordinator::HasLaunchServerSetupSync(const DotaLobbyState &lobby) const noexcept
{
    return lobby.active && lobby.lobby_id != 0 && lobby.match_id != 0 &&
           lobby.game_start_time != 0 && !lobby.connect.empty();
}

bool DotaGcCoordinator::HasLaunchServerSetupSync() const
{
    return HasLaunchServerSetupSync(CurrentLobby());
}

void DotaGcCoordinator::MarkLaunchPhase(uint32 phase, const char *reason)
{
    const DotaLobbyState current = CurrentLobby();
    if (current.launch_phase >= phase)
        return;

    MutateAuthoritativeLobby(reason ? reason : "launch_phase", [phase](DotaLobbyState &s) {
        if (s.launch_phase < phase)
            s.launch_phase = phase;
    });
}

bool DotaGcCoordinator::TryAdvanceLaunchToRun(
    const char *note,
    uint32 trigger_emsg,
    uint64 source_job,
    const char *reason)
{
    const DotaLobbyState current = CurrentLobby();
    if (!HasLaunchServerSetupSync(current) || current.launch_phase < GBE_kDotaLaunchPhaseSetupSynced)
        return false;

    MarkLaunchPhase(GBE_kDotaLaunchPhaseRunQueued, reason ? reason : "launch_run_queued");

    return TryQueueRuntimeLobbyDetailsUpdate(
        note ? note : "runtime packet after launch run gate",
        trigger_emsg,
        source_job,
        2u,
        0u);
}

bool DotaGcCoordinator::AdoptGenericLobbyOwnerIfNeeded(DotaLobbyState &lobby, const char *reason)
{
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0)
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!generic_lobby_id.IsLobby())
        return false;

    CSteamID generic_owner = steam_client->steam_matchmaking->GetLobbyOwner(generic_lobby_id);
    if (!generic_owner.IsValid() || generic_owner.ConvertToUint64() == 0 || generic_owner.ConvertToUint64() == lobby.owner_steam_id)
        return false;

    const uint64 previous_owner_steam_id = lobby.owner_steam_id;
    const uint64 new_owner_steam_id = generic_owner.ConvertToUint64();
    const uint64 local_steam_id = LocalSteamId64();

    if (!is_server_ &&
        local_steam_id != 0ull &&
        previous_owner_steam_id != 0ull &&
        previous_owner_steam_id != local_steam_id &&
        new_owner_steam_id == local_steam_id &&
        lobby.lan &&
        lobby.state == 2u &&
        lobby.match_id != 0ull &&
        !lobby.connect.empty()) {
        if (!owner_adoption_suppressed_logged_) {
            owner_adoption_suppressed_logged_ = true;
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Ignored generic lobby owner adoption during launched LAN peer disconnect reason=%s dota_lobby_id=%llu",
                reason ? reason : "unknown",
                static_cast<unsigned long long>(lobby.lobby_id));
        }
        return false;
    }

    GBE_DotaLobbyMemberState new_owner{};
    new_owner.steam_id = new_owner_steam_id;
    new_owner.account_id = generic_owner.GetAccountID();
    new_owner.team = GBE_kDotaTeamGoodGuys;
    new_owner.slot = 0u;
    new_owner.connected = lobby.state == 3u;

    for (const GBE_DotaLobbyMemberState &member : lobby.members) {
        if (member.steam_id == new_owner_steam_id) {
            new_owner = member;
            break;
        }
    }

    lobby.owner_steam_id = new_owner_steam_id;
    lobby.owner_account_id = new_owner.account_id;
    lobby.owner_team = new_owner.team;
    lobby.owner_slot = new_owner.slot;
    lobby.owner_hero_id = new_owner.hero_id;
    lobby.owner_connected = new_owner.connected;
    if (new_owner_steam_id == local_steam_id) {
        lobby.owner_name = LocalPlayerName();
    } else {
        const char *owner_name = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
        lobby.owner_name = ResolveLobbyMemberPersonaName(
            steam_client,
            steam_client->steam_matchmaking,
            generic_lobby_id,
            new_owner_steam_id,
            local_steam_id,
            LocalPlayerName(),
            new_owner_steam_id,
            owner_name ? std::string(owner_name) : std::string(),
            new_owner.name);
        if (lobby.owner_name.empty())
            lobby.owner_name = "Lobby Host";
    }
    new_owner.name = lobby.owner_name;

    GBE_UpsertDotaLobbyMember(lobby.members, new_owner);
    return true;
}

bool DotaGcCoordinator::CaptureCurrentLobbyState(const char *reason, DotaLobbyState &snapshot, bool sync_cursors)
{
    if (sync_cursors)
        SyncInstanceCursors(reason);

    DotaLobbyState current = CurrentLobby();
    if (!current.active || current.lobby_id == 0)
        return false;

    if (current.generic_lobby_id == 0) {
        snapshot = std::move(current);
        return true;
    }

    Steam_Client *steam_client = get_steam_client();
    Steam_Matchmaking *mm = steam_client ? steam_client->steam_matchmaking : nullptr;
    CSteamID generic_lobby_id((uint64)current.generic_lobby_id);
    if (!mm || !generic_lobby_id.IsLobby()) {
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

    const std::string local_name = is_server_ ? std::string() : LocalPlayerName();
    bool adopted_local_owner = false;
    bool need_publish_local_member_data = false;
    DotaLobbyState synced = MutateAuthoritativeLobby(
        reason ? reason : "sync_from_matchmaking_kv",
        [&](DotaLobbyState &s) {
            // Remote guests pull room settings & match runtime state from cross-machine Matchmaking KV;
            // the local owner process already holds authoritative state in DotaSessionHub (monotonically guarded).
            if (!local_process_owns_lobby) {
                const std::string kv_owner_name = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
                if (!kv_owner_name.empty())
                    s.owner_name = kv_owner_name;
                const std::string kv_state = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey);
                const std::string kv_game_state = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey);
                const std::string kv_match_id = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey);
                const std::string kv_server_id = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey);
                const std::string kv_connect = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey);
                const std::string kv_start_time = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey);
                const std::string kv_room_name = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey);
                const std::string kv_game_mode = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameModeKey);
                const std::string kv_region = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerRegionKey);
                const std::string kv_lan_ping = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyLanPingKey);
                const std::string kv_pass_key = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyPassKeyKey);
                const std::string kv_cheats = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey);
                const std::string kv_bots = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey);
                const std::string kv_spec = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey);
                const std::string kv_vis = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey);
                const std::string kv_bdr = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey);
                const std::string kv_bdd = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey);
                const std::string kv_br = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey);
                const std::string kv_bd = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey);
                const std::string kv_tv_sec = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvSecretCodeKey);
                const std::string kv_tv_port = mm->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvPortKey);

                if (!kv_state.empty())
                    s.state = GBE_ParseUint32OrZero(kv_state.c_str());
                if (!kv_game_state.empty())
                    s.game_state = GBE_ParseUint32OrZero(kv_game_state.c_str());
                const uint64 parsed_match_id = GBE_ParseUint64OrZero(kv_match_id.c_str());
                if (!kv_match_id.empty() && (parsed_match_id != 0ull || s.match_id == 0ull))
                    s.match_id = parsed_match_id;
                const uint64 parsed_server_id = GBE_ParseUint64OrZero(kv_server_id.c_str());
                if (!kv_server_id.empty() && (parsed_server_id != 0ull || s.server_id == 0ull || s.match_id == 0ull))
                    s.server_id = parsed_server_id;
                if (!kv_connect.empty())
                    s.connect = GBE_NormalizeDotaPracticeLobbyConnect(kv_connect);
                if (!kv_start_time.empty())
                    s.game_start_time = GBE_ParseUint32OrZero(kv_start_time.c_str());
                if (!kv_room_name.empty())
                    s.room_name = kv_room_name;
                if (!kv_game_mode.empty())
                    s.game_mode = GBE_ParseUint32OrZero(kv_game_mode.c_str());
                if (!kv_region.empty())
                    s.server_region = GBE_ParseUint32OrZero(kv_region.c_str());
                if (!kv_lan_ping.empty())
                    s.lan_host_ping_location = kv_lan_ping;
                if (!kv_pass_key.empty())
                    s.pass_key = kv_pass_key;
                if (!kv_cheats.empty())
                    s.allow_cheats = GBE_ParseUint32OrZero(kv_cheats.c_str()) != 0u;
                if (!kv_bots.empty())
                    s.fill_with_bots = GBE_ParseUint32OrZero(kv_bots.c_str()) != 0u;
                if (!kv_spec.empty())
                    s.allow_spectating = GBE_ParseUint32OrZero(kv_spec.c_str()) != 0u;
                if (!kv_vis.empty())
                    s.visibility = GBE_ParseUint32OrZero(kv_vis.c_str());
                if (!kv_bdr.empty())
                    s.bot_difficulty_radiant = GBE_ParseUint32OrZero(kv_bdr.c_str());
                if (!kv_bdd.empty())
                    s.bot_difficulty_dire = GBE_ParseUint32OrZero(kv_bdd.c_str());
                if (!kv_br.empty())
                    s.bot_radiant = GBE_ParseUint64OrZero(kv_br.c_str());
                if (!kv_bd.empty())
                    s.bot_dire = GBE_ParseUint64OrZero(kv_bd.c_str());
                if (!kv_tv_sec.empty())
                    s.tv_secret_code = GBE_ParseUint64OrZero(kv_tv_sec.c_str());
                if (!kv_tv_port.empty())
                    s.tv_port = GBE_ParseUint32OrZero(kv_tv_port.c_str());
            }

            (void)mm->RepairLobbyOwnerIfMissing(generic_lobby_id, reason ? reason : "capture_current_lobby_state");
            if (AdoptGenericLobbyOwnerIfNeeded(s, reason ? reason : "capture_current_lobby_state") &&
                s.owner_steam_id == local_steam_id) {
                adopted_local_owner = true;
            }

            std::vector<GBE_DotaLobbyMemberState> members;
            const std::vector<CSteamID> generic_members = mm->GetLobbyMemberListSnapshot(generic_lobby_id);
            const bool preserve_launched_lan_members =
                s.lan && s.match_id != 0ull && s.state >= 1u && !generic_members.empty();
            bool owner_in_generic_members = false;

            for (const CSteamID &member_id : generic_members) {
                if (!member_id.IsValid())
                    continue;
                if (member_id.ConvertToUint64() == s.owner_steam_id)
                    owner_in_generic_members = true;

                std::string existing_member_name;
                for (const GBE_DotaLobbyMemberState &existing : s.members) {
                    if (existing.steam_id == member_id.ConvertToUint64()) {
                        existing_member_name = existing.name;
                        break;
                    }
                }

                GBE_DotaLobbyMemberState member{};
                member.steam_id = member_id.ConvertToUint64();
                member.account_id = member_id.GetAccountID();
                member.connected = s.state == 3u;
                member.name = ResolveLobbyMemberPersonaName(
                    steam_client,
                    mm,
                    generic_lobby_id,
                    member.steam_id,
                    is_server_ ? 0ull : local_steam_id,
                    local_name,
                    s.owner_steam_id,
                    s.owner_name,
                    existing_member_name);
                if (member.steam_id == s.owner_steam_id &&
                    !member.name.empty() &&
                    (s.owner_name.empty() || s.owner_name == "Lobby Host")) {
                    s.owner_name = member.name;
                }

                if (!is_server_ && local_steam_id != 0ull && member.steam_id == local_steam_id && !local_name.empty()) {
                    const char *published_name = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberNameKey);
                    if (!published_name || published_name[0] == '\0')
                        need_publish_local_member_data = true;
                }

                if (member.steam_id == s.owner_steam_id) {
                    member.account_id = s.owner_account_id;
                    member.team = s.owner_team;
                    member.slot = s.owner_slot;
                    member.hero_id = s.owner_hero_id;
                    member.connected = s.owner_connected || s.state == 3u;
                    if (!local_process_owns_lobby && member.steam_id != local_steam_id) {
                        const char *owner_team_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                        if (owner_team_raw && owner_team_raw[0] != '\0') {
                            member.team = GBE_ParseUint32OrZero(owner_team_raw);
                            s.owner_team = member.team;
                        }
                        const char *owner_slot_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey);
                        if (owner_slot_raw && owner_slot_raw[0] != '\0') {
                            member.slot = GBE_ParseUint32OrZero(owner_slot_raw);
                            s.owner_slot = member.slot;
                        }
                        const uint32 kv_hero = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                        if (kv_hero != 0u) {
                            member.hero_id = kv_hero;
                            s.owner_hero_id = kv_hero;
                        }
                        member.connected = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
                        s.owner_connected = member.connected;
                    }
                } else {
                    const char *member_team_raw = mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberTeamKey);
                    member.team = (member_team_raw && member_team_raw[0] != '\0')
                        ? GBE_ParseUint32OrZero(member_team_raw)
                        : GBE_kDotaTeamPlayerPool;
                    member.slot = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberSlotKey));
                    member.hero_id = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberHeroKey));
                    member.connected = GBE_ParseUint32OrZero(mm->GetLobbyMemberData(generic_lobby_id, member_id, GBE_kDotaGenericLobbyMemberConnectedKey)) != 0u;
                    if (preserve_launched_lan_members) {
                        for (const GBE_DotaLobbyMemberState &existing : s.members) {
                            if (existing.steam_id == member.steam_id) {
                                if (existing.connected)
                                    member.connected = true;
                                if (member.leaver_status == 0u && existing.leaver_status != 0u && !member.connected)
                                    member.leaver_status = existing.leaver_status;
                                break;
                            }
                        }
                    }
                }
                GBE_UpsertDotaLobbyMember(members, member);
            }

            for (const GBE_DotaLobbyMemberState &existing : s.members) {
                const bool missing_from_generic =
                    existing.steam_id != 0ull &&
                    !GBE_DotaLobbyMembersContainSteamId(members, existing.steam_id);
                if (generic_members.empty() || (!is_server_ && existing.steam_id == local_steam_id) || (preserve_launched_lan_members && missing_from_generic)) {
                    GBE_DotaLobbyMemberState preserved = existing;
                    if (preserved.name.empty() && preserved.steam_id != 0ull) {
                        preserved.name = ResolveLobbyMemberPersonaName(
                            steam_client,
                            mm,
                            generic_lobby_id,
                            preserved.steam_id,
                            is_server_ ? 0ull : local_steam_id,
                            local_name,
                            s.owner_steam_id,
                            s.owner_name,
                            existing.name);
                    }
                    if (preserve_launched_lan_members && missing_from_generic && preserved.steam_id != s.owner_steam_id)
                        preserved.connected = false;
                    GBE_UpsertDotaLobbyMember(members, preserved);
                }
            }

            GBE_DotaLobbyMemberState owner{};
            owner.steam_id = s.owner_steam_id;
            owner.account_id = s.owner_account_id;
            owner.team = s.owner_team;
            owner.slot = s.owner_slot;
            owner.hero_id = s.owner_hero_id;
            owner.connected = s.owner_connected || s.state == 3u;
            owner.name = s.owner_name;
            if (owner_in_generic_members || generic_members.empty())
                GBE_UpsertDotaLobbyMember(members, owner);

            s.members = std::move(members);
        },
        /*allow_client_override=*/!local_process_owns_lobby,
        /*publish_server_lan_kv=*/false);

    if (adopted_local_owner) {
        PublishPracticeLobbyLocalMemberData(reason ? reason : "adopt_generic_owner");
        PublishPracticeLobbyMetadata(reason ? reason : "adopt_generic_owner");
    } else if (need_publish_local_member_data) {
        PublishPracticeLobbyLocalMemberData(reason ? reason : "generic_lobby_member_sync");
    }

    snapshot = std::move(synced);
    return true;
}

bool DotaGcCoordinator::CaptureCurrentLobbyStateWithPreviousSlots(
    const char *reason,
    const std::vector<GBE_DotaLobbyMemberState> &previous_members,
    uint64 previous_owner_steam_id,
    DotaLobbyState &snapshot)
{
    if (!CaptureCurrentLobbyState(reason, snapshot, false))
        return false;

    const uint64 new_owner_steam_id = snapshot.owner_steam_id;
    std::vector<GBE_DotaLobbyMemberState> preserved_members = snapshot.members;
    GBE_PreserveDotaLobbyOwnerTransferSlots(preserved_members, previous_members, previous_owner_steam_id, new_owner_steam_id);
    if (!GBE_DotaLobbyMembersEqual(snapshot.members, preserved_members)) {
        snapshot = MutateAuthoritativeLobby(
            reason ? reason : "owner_transfer_preserve_slots",
            [&](DotaLobbyState &s) { s.members = preserved_members; });
    }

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
    if (!CaptureCurrentLobbyStateWithPreviousSlots(
            reason ? reason : "generic_lobby_members_changed",
            before.members,
            before.owner_steam_id,
            after)) {
        return false;
    }

    const bool owner_changed =
        before.owner_steam_id != after.owner_steam_id ||
        before.owner_account_id != after.owner_account_id ||
        before.owner_name != after.owner_name;
    const bool runtime_changed =
        before.state != after.state ||
        before.game_state != after.game_state ||
        before.match_id != after.match_id ||
        before.server_id != after.server_id ||
        before.connect != after.connect ||
        before.game_start_time != after.game_start_time;
    const bool settings_changed =
        before.room_name != after.room_name ||
        before.game_mode != after.game_mode ||
        before.server_region != after.server_region ||
        before.lan_host_ping_location != after.lan_host_ping_location ||
        before.allow_cheats != after.allow_cheats ||
        before.fill_with_bots != after.fill_with_bots ||
        before.allow_spectating != after.allow_spectating ||
        before.pass_key != after.pass_key ||
        before.visibility != after.visibility ||
        before.bot_difficulty_radiant != after.bot_difficulty_radiant ||
        before.bot_difficulty_dire != after.bot_difficulty_dire ||
        before.bot_radiant != after.bot_radiant ||
        before.bot_dire != after.bot_dire;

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

    const bool members_changed = !GBE_DotaLobbyMembersEqual(before.members, after.members);
    if (!owner_changed && !runtime_changed && !settings_changed && !members_changed)
        return false;

    if (members_changed && after.game_state == 0u) {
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
        if (BuildAuthoritativePracticeLobbyDetailsUpdate(after, GetLobbyOwnerName(), postgame_response_26, true)) {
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
    const bool sent_details_update = BuildAuthoritativePracticeLobbyDetailsUpdate(after, GetLobbyOwnerName(), response_26, lan_launch_active);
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
            if (runtime_changed)
                ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "generic_lobby_runtime_changed");
        }
    }

    if (after.has_chat_channel && after.chat_channel_id != 0) {
        Steam_Client *steam_client = get_steam_client();
        for (const GBE_DotaLobbyMemberState &joined_member : joined_members) {
            std::string joined_name;
            if (steam_client && steam_client->steam_matchmaking && after.generic_lobby_id != 0ull) {
                const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(
                    CSteamID((uint64)after.generic_lobby_id),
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
            if (joined_name.empty() && !joined_member.name.empty())
                joined_name = joined_member.name;
            if (joined_name.empty())
                joined_name = "Lobby Member";

            std::string response_7013;
            if (GBE_BuildDotaOtherJoinedChannelPayload(after.chat_channel_id, joined_name, joined_member.steam_id, response_7013)) {
                host_.push_incoming_immediate(GBE_kDotaOtherJoinedChannel | GBE_kProtoMask, response_7013);
            }
        }

        std::vector<GBE_DotaLobbyMemberState> active_chat_members;
        for (const GBE_DotaLobbyMemberState &member : after.members) {
            if (member.steam_id != 0ull)
                active_chat_members.push_back(member);
        }

        std::string response_7010;
        if (GBE_BuildDotaJoinChatChannelResponsePayload(
                local_steam_id,
                after.generic_lobby_id,
                after.chat_channel_id,
                after.chat_channel_name,
                LocalPlayerName(),
                active_chat_members,
                after.owner_steam_id,
                after.owner_name,
                after.chat_channel_type,
                response_7010)) {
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

    const std::string local_name = LocalPlayerName();
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberTeamKey, std::to_string(local_member->team).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberSlotKey, std::to_string(local_member->slot).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberHeroKey, std::to_string(local_member->hero_id).c_str());
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberConnectedKey, local_member->connected ? "1" : "0");
    steam_client->steam_matchmaking->SetLobbyMemberData(generic_lobby_id, GBE_kDotaGenericLobbyMemberNameKey, local_name.c_str());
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

    const std::string normalized_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    const uint64 zero_srv = 0ull;
    GetDotaSessionHub().UpdateSharedLobbyEndpoint(
        lobby.lobby_id,
        &normalized_connect,
        lobby.match_id == 0 ? &zero_srv : nullptr,
        reason,
        is_server_,
        static_cast<const void *>(&host_));
    lobby = CurrentLobby();

    Steam_Matchmaking *mm = steam_client->steam_matchmaking;
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMarkerKey, GBE_kDotaGenericLobbyMarkerValue);
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyDotaLobbyIdKey, std::to_string(lobby.lobby_id).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyRoomNameKey, (lobby.room_name.empty() ? std::string("Lobby") : lobby.room_name).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameModeKey, std::to_string(lobby.game_mode).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerRegionKey, std::to_string(lobby.server_region).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyLanPingKey, lobby.lan_host_ping_location.c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyPassKeyKey, lobby.pass_key.c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowCheatsKey, lobby.allow_cheats ? "1" : "0");
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyFillWithBotsKey, lobby.fill_with_bots ? "1" : "0");
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyAllowSpectatingKey, lobby.allow_spectating ? "1" : "0");
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyVisibilityKey, std::to_string(lobby.visibility).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyRadiantKey, std::to_string(lobby.bot_difficulty_radiant).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDifficultyDireKey, std::to_string(lobby.bot_difficulty_dire).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotRadiantKey, std::to_string(lobby.bot_radiant).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyBotDireKey, std::to_string(lobby.bot_dire).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey, std::to_string(lobby.owner_steam_id).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerAccountIdKey, std::to_string(lobby.owner_account_id).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey, (lobby.owner_name.empty() ? LocalPlayerName() : lobby.owner_name).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyStateKey, std::to_string(lobby.state).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStateKey, std::to_string(lobby.game_state).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyMatchIdKey, std::to_string(lobby.match_id).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyServerIdKey, std::to_string(lobby.server_id).c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyConnectKey, normalized_connect.c_str());
    mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyGameStartTimeKey, std::to_string(lobby.game_start_time).c_str());
    if (lobby.tv_secret_code != 0)
        mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvSecretCodeKey, std::to_string(lobby.tv_secret_code).c_str());
    if (lobby.tv_port != 0)
        mm->SetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyTvPortKey, std::to_string(lobby.tv_port).c_str());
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
    const uint32 local_account_id = LocalAccountId();
    const std::string local_name = LocalPlayerName();

    for (const CSteamID &generic_lobby_id : mm->GetLobbyListSnapshot()) {
        DotaLobbyState snapshot{};
        if (DeserializeLobbySnapshotFromMatchmakingKv(
                mm, generic_lobby_id, local_steam_id, local_account_id, local_name, reason, snapshot)) {
            snapshots.push_back(std::move(snapshot));
        }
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
        peer->pending_reset_after_cache_unsubscribed_ = false;
        peer->pending_reset_after_cache_unsubscribed_lobby_id_ = 0;
        peer->pending_abandon_finalize_after_7014_ = false;
        peer->pending_abandon_finalize_lobby_id_ = 0;
        if (clear_queued_messages)
            peer->host().clear_message_queues();
    }

    GetDotaSessionHub().ResetSharedLobby(reason, is_server_, static_cast<const void *>(&host_));
    GetDotaSessionHub().ClearPostGameChannel();
    GetDotaSessionHub().ClearNormalSignoutAfter25();

    if (previous_lobby_id != 0 && GetDotaSessionHub().suppressed_abandon_lobby_id() != previous_lobby_id)
        ClearAbandonedLobbySuppression(previous_lobby_id, reason ? reason : "reset_gc_memory");

    UpdateGenericLobbyTrackingFlags(0);
    host_showcase_equip_pushed_ = false;
    private_lobby_snapshot_replayed_ = false;
    last_launch_state_pushed_game_state_ = 0;
    pending_reset_after_cache_unsubscribed_ = false;
    pending_reset_after_cache_unsubscribed_lobby_id_ = 0;
    pending_abandon_finalize_after_7014_ = false;
    pending_abandon_finalize_lobby_id_ = 0;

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
    if (is_server_) {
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

    const bool lan_launch_active = lobby.lan && lobby.match_id != 0ull;

    std::string response_24;
    if (!BuildAuthoritativePracticeLobbyCacheSubscribed(lobby, GetLobbyOwnerName(), response_24, lan_launch_active))
        return;

    std::string response_26;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(lobby, GetLobbyOwnerName(), response_26, lan_launch_active))
        return;

    RecordLobbyCacheSubscriptionState(response_24, reason ? reason : "replay_current_private_lobby_snapshot");
    host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
    host_.push_incoming_immediate(
        GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
        response_26,
        true,
        lobby.state,
        lobby.game_state);
    private_lobby_snapshot_replayed_ = true;
}

void DotaGcCoordinator::PushLaunchStateToClientPeer(const char *reason)
{
    const DotaLobbyState current = CurrentLobby();
    if (ShouldSuppressAbandonedLobby(current.lobby_id))
        return;

    DotaGcCoordinator *target = is_server_ ? PeerCoordinator() : this;
    if (!target || target->is_server())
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

    std::string response_24;
    if (!target->BuildAuthoritativePracticeLobbyCacheSubscribed(lobby, target->GetLobbyOwnerName(), response_24, target_owner_lan_launch))
        return;

    std::string response_26;
    if (!target->BuildAuthoritativePracticeLobbyDetailsUpdate(lobby, target->GetLobbyOwnerName(), response_26, target_owner_lan_launch))
        return;

    target->RecordLobbyCacheSubscriptionState(response_24, reason ? reason : "push_launch_state_to_client");
    target->host().push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, response_24);
    target->host().push_incoming_immediate(
        GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask,
        response_26,
        true,
        lobby.state,
        lobby.game_state);
    target->ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "push_launch_state_to_client");
    target->last_launch_state_pushed_game_state_ = lobby.game_state;
}

bool DotaGcCoordinator::BuildAuthoritativePracticeLobbyCacheSubscribed(
    const DotaLobbyState &lobby,
    const std::string &player_name,
    std::string &message,
    bool preserve_server_id)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GetLobbyOwnerAccountId();
    const bool launch_started = lobby.match_id != 0;
    const std::string effective_player_name = player_name.empty() ? GetLobbyOwnerName() : player_name;
    const std::string effective_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    uint64 effective_server_id = 0ull;
    if (preserve_server_id && launch_started) {
        effective_server_id = lobby.server_id;
        if (effective_server_id == 0ull) {
            if (is_server_) {
                effective_server_id = LocalSteamId64();
            } else if (owner_steam_id == LocalSteamId64()) {
                Steam_Client *steam_client = get_steam_client();
                if (steam_client && steam_client->settings_server)
                    effective_server_id = steam_client->settings_server->get_local_steam_id().ConvertToUint64();
            }
        }
    }

    DotaLobbyState effective_lobby = lobby;
    effective_lobby.server_id = effective_server_id;
    effective_lobby.connect = effective_connect;

    if (lobby.members.size() > 1)
        return BuildCurrentPracticeLobbyCacheSubscribedPayload(effective_lobby, effective_player_name, message);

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

    return BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(effective_lobby, effective_player_name, message);
}

bool DotaGcCoordinator::BuildAuthoritativePracticeLobbyDetailsUpdate(
    const DotaLobbyState &lobby,
    const std::string &player_name,
    std::string &message,
    bool preserve_server_id)
{
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    const uint32 owner_account_id = lobby.owner_account_id != 0 ? lobby.owner_account_id : GetLobbyOwnerAccountId();
    const std::string effective_player_name = player_name.empty() ? GetLobbyOwnerName() : player_name;
    const std::string effective_connect = GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect);
    const uint32 startup_account_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(owner_account_id, lobby.state, lobby.game_state);
    uint64 effective_server_id = 0ull;
    if (preserve_server_id && lobby.match_id != 0) {
        effective_server_id = lobby.server_id;
        if (effective_server_id == 0ull) {
            if (is_server_) {
                effective_server_id = LocalSteamId64();
            } else if (owner_steam_id == LocalSteamId64()) {
                Steam_Client *steam_client = get_steam_client();
                if (steam_client && steam_client->settings_server)
                    effective_server_id = steam_client->settings_server->get_local_steam_id().ConvertToUint64();
            }
        }
    }

    DotaLobbyState effective_lobby = lobby;
    effective_lobby.server_id = effective_server_id;
    effective_lobby.connect = effective_connect;

    if (lobby.members.size() > 1)
        return BuildCurrentPracticeLobbyDetailsUpdate(effective_lobby, effective_player_name, message);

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

    return BuildCurrentPracticeLobbyDetailsUpdate(effective_lobby, effective_player_name, message);
}

uint64 DotaGcCoordinator::GetLobbyOwnerSteamId() const
{
    const DotaLobbyState lobby = CurrentLobby();
    if (lobby.owner_steam_id != 0)
        return lobby.owner_steam_id;
    return LocalSteamId64();
}

uint32 DotaGcCoordinator::GetLobbyOwnerAccountId() const
{
    const DotaLobbyState lobby = CurrentLobby();
    if (lobby.owner_account_id != 0)
        return lobby.owner_account_id;
    return LocalAccountId();
}

std::string DotaGcCoordinator::GetLobbyOwnerName() const
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.owner_name.empty())
        return lobby.owner_name;
    return LocalPlayerName();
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
    constexpr uint16 lobby_port = 27015u;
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
