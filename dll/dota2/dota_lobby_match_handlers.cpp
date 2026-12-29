/* Dota 2 Practice Lobby, Invites, Match Launch, Abandon/Signout & SourceTV Spectating Handlers */

#include "dota2/dota_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include <dota/dota_gcmessages.pb.h>

namespace gbe {
namespace dota {

bool DotaGcCoordinator::HandlePracticeLobbyCreateRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    uint64 request_job_id)
{
    ResetGcMemory("7038_create", true, true);

    DotaLobbyState created{};
    created.valid = true;
    created.active = true;
    created.lobby_id = GBE_GenerateDotaLobbyId();
    created.lan = true;
    created.fill_with_bots = true;
    created.bot_difficulty_dire = 4;
    created.owner_steam_id = LocalSteamId64();
    created.owner_account_id = LocalAccountId();
    created.owner_name = LocalPlayerName();
    created.owner_team = GBE_kDotaTeamGoodGuys;
    created.owner_slot = 1;

    GBE_DotaLobbyMemberState owner_member{};
    owner_member.steam_id = created.owner_steam_id;
    owner_member.account_id = created.owner_account_id;
    owner_member.team = created.owner_team;
    owner_member.slot = created.owner_slot;
    owner_member.connected = false;
    owner_member.name = created.owner_name;
    GBE_UpsertDotaLobbyMember(created.members, owner_member);

    GBE_DotaPracticeLobbyCreateRequest request{};
    if (GBE_ParseDotaPracticeLobbyCreateBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        if (request.has_lobby_details) {
            const GBE_DotaPracticeLobbyDetailsRequest &details = request.lobby_details;
            if (details.has_room_name)
                created.room_name = details.room_name;
            if (details.has_server_region)
                created.server_region = details.server_region;
            if (details.has_lan)
                created.lan = details.lan;
            if (details.has_lan_host_ping_location)
                created.lan_host_ping_location = details.lan_host_ping_location;
            if (details.has_game_mode)
                created.game_mode = details.game_mode;
            if (details.has_bot_difficulty_radiant)
                created.bot_difficulty_radiant = details.bot_difficulty_radiant;
            if (details.has_allow_cheats)
                created.allow_cheats = details.allow_cheats;
            if (details.has_fill_with_bots)
                created.fill_with_bots = details.fill_with_bots;
            if (details.has_allow_spectating)
                created.allow_spectating = details.allow_spectating;
            if (details.has_visibility)
                created.visibility = details.visibility;
            if (details.has_bot_difficulty_dire)
                created.bot_difficulty_dire = details.bot_difficulty_dire;
            if (details.has_bot_radiant)
                created.bot_radiant = details.bot_radiant;
            if (details.has_bot_dire)
                created.bot_dire = details.bot_dire;
            if (details.has_pass_key)
                created.pass_key = details.pass_key;
        }
        if (request.has_pass_key && created.pass_key.empty())
            created.pass_key = request.pass_key;
    }

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking) {
        CSteamID generic_lobby_id = steam_client->steam_matchmaking->CreateLobbyImmediate(k_ELobbyTypeInvisible, 10);
        if (generic_lobby_id.IsLobby())
            created.generic_lobby_id = generic_lobby_id.ConvertToUint64();
    }

    GetDotaSessionHub().PublishSharedLobby(created, "7038_create", is_server_, static_cast<const void *>(&host_));
    UpdateGenericLobbyTrackingFlags(created.generic_lobby_id);
    SyncSettingsLobbyFromGenericLobby(created, "7038_create");
    PublishPracticeLobbyMetadata("7038_create");
    PublishPracticeLobbyLocalMemberData("7038_create");

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] State creating path=%s request_job=%llu NewLobbyID=%llu GenericLobbyID=%llu room=%s server_region=%u lan=%u lan_ping=%s mode=%u pass_len=%zu",
        delivery.wrapped ? "wrapped" : "direct",
        static_cast<unsigned long long>(request_job_id),
        static_cast<unsigned long long>(created.lobby_id),
        static_cast<unsigned long long>(created.generic_lobby_id),
        created.room_name.c_str(),
        created.server_region,
        created.lan ? 1u : 0u,
        created.lan_host_ping_location.c_str(),
        created.game_mode,
        created.pass_key.size());

    std::string response_24;
    if (!BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(GetLobbyOwnerName(), response_24)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building template 24 cache update for LobbyID=%llu",
                        static_cast<unsigned long long>(created.lobby_id));
        return true;
    }

    std::string response_7055;
    if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for LobbyID=%llu",
                        static_cast<unsigned long long>(created.lobby_id));
        return true;
    }

    RecordLobbyCacheSubscriptionState(response_24, delivery.wrapped ? "7038_create_wrapped" : "7038_create_direct");
    if (!SendGcPacket(delivery, GBE_kDotaCacheSubscribed, response_24))
        return true;
    if (!SendGcPacket(delivery, GBE_kDotaPracticeLobbyResponse, response_7055))
        return true;

    return true;
}

namespace {

uint32 CountActiveLobbyPlayers(const DotaLobbyState &lobby) noexcept {
    uint32 count = 0u;
    bool counted_owner = false;
    for (const auto &m : lobby.members) {
        if (m.steam_id == 0ull)
            continue;
        ++count;
        if (m.steam_id == lobby.owner_steam_id)
            counted_owner = true;
    }
    if (!counted_owner && lobby.owner_steam_id != 0ull)
        ++count;
    return count > 0u ? count : 1u;
}

constexpr uint32 kDotaJoinResultIncorrectPassword = 6u;

} // namespace

bool DotaGcCoordinator::HandleLobbyListRequest(
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    const DotaLobbyState lobby = CurrentLobby();
    const bool finishing_leave = lobby.pending_leave_after_7040 && lobby.pending_leave_lobby_id != 0;
    const uint64 leaving_lobby_id = lobby.pending_leave_lobby_id;

    std::string response_25;
    if (finishing_leave && !GBE_BuildDotaLobbyCacheUnsubscribedPayload(leaving_lobby_id, response_25))
        return true;

    std::vector<DotaLobbyState> lobby_snapshots;
    if (!finishing_leave)
        lobby_snapshots = GetGenericLobbySnapshots("8011_lobby_list");
    if (!finishing_leave && lobby.active && lobby.lobby_id != 0) {
        const uint64 local_lobby_id = lobby.lobby_id;
        const bool already_included = std::any_of(
            lobby_snapshots.begin(), lobby_snapshots.end(),
            [local_lobby_id](const DotaLobbyState &snapshot) { return snapshot.lobby_id == local_lobby_id; });
        if (!already_included)
            lobby_snapshots.push_back(lobby);
    }

    std::vector<std::string> entries;
    for (const DotaLobbyState &snapshot : lobby_snapshots) {
        entries.push_back(GBE_BuildDotaPracticeLobbyListEntryBody(
            snapshot.lobby_id,
            snapshot.owner_account_id != 0u ? snapshot.owner_account_id : LocalAccountId(),
            snapshot.owner_name.empty() ? LocalPlayerName() : snapshot.owner_name,
            snapshot.room_name,
            snapshot.game_mode,
            snapshot.server_region,
            !snapshot.pass_key.empty(),
            CountActiveLobbyPlayers(snapshot),
            10u,
            snapshot.lan_host_ping_location));
    }

    std::string response_8012;
    if (!GBE_BuildDotaLobbyListResponsePayload(entries, response_8012))
        return true;

    if (finishing_leave) {
        if (!SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25))
            return true;
        ResetGcMemory("7040_leave_after_lobby_list", true, false);
    }

    if (!SendGcPacket(delivery, GBE_kDotaLobbyListResponse, response_8012))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Sent lobby list response 8012 entries=%zu finishing_leave=%u request_job=%llu has_job=%u wrapped=%d",
        entries.size(),
        finishing_leave ? 1u : 0u,
        static_cast<unsigned long long>(request_job_id),
        has_request_job ? 1u : 0u,
        delivery.wrapped ? 1 : 0);
    return true;
}

bool DotaGcCoordinator::HandleFriendPracticeLobbyListRequest(const gc::GcDeliveryContext &delivery)
{
    std::vector<std::string> entries;
    const std::vector<DotaLobbyState> lobby_snapshots = GetGenericLobbySnapshots("7111_friend_lobby_list");
    for (const DotaLobbyState &snapshot : lobby_snapshots) {
        entries.push_back(GBE_BuildDotaPracticeLobbyListEntryBody(
            snapshot.lobby_id,
            snapshot.owner_account_id != 0u ? snapshot.owner_account_id : LocalAccountId(),
            snapshot.owner_name.empty() ? LocalPlayerName() : snapshot.owner_name,
            snapshot.room_name,
            snapshot.game_mode,
            snapshot.server_region,
            !snapshot.pass_key.empty(),
            CountActiveLobbyPlayers(snapshot),
            10u,
            snapshot.lan_host_ping_location));
    }

    std::string response_7112;
    if (!GBE_BuildDotaFriendPracticeLobbyListResponsePayload(entries, response_7112))
        return true;

    SendGcPacket(delivery, GBE_kDotaFriendPracticeLobbyListResponse, response_7112);
    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbyJoinRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id,
    bool send_join_response)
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
    DotaLobbyState matched_lobby{};
    const bool matched_generic_lobby = request.has_lobby_id && request.lobby_id != 0 &&
        FindGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "7044_join");

    // Enforce pass_key on manual lobby joins (send_join_response == true); invite acceptance (4513) bypasses pass_key.
    if (send_join_response && matched_generic_lobby && !matched_lobby.pass_key.empty() &&
        request.pass_key != matched_lobby.pass_key) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Rejecting 7044 join for password-protected lobby=%llu (incorrect pass_key)",
            static_cast<unsigned long long>(matched_lobby.lobby_id));
        std::string reject_7113;
        if (GBE_BuildDotaPracticeLobbyJoinResponsePayload(
                has_request_job, request_job_id, kDotaJoinResultIncorrectPassword, reject_7113)) {
            SendGcPacket(delivery, GBE_kDotaPracticeLobbyJoinResponse, reject_7113);
        }
        return true;
    }

    const uint64 local_steam_id = LocalSteamId64();
    const uint32 local_account_id = LocalAccountId();
    const std::string local_name = LocalPlayerName();

    DotaLobbyState joined = MutateAuthoritativeLobby(
        "7044_join",
        [&](DotaLobbyState &s) {
            if (!s.active || s.lobby_id == 0) {
                s = DotaLobbyState{};
                s.valid = true;
                s.active = true;
                s.lobby_id = request.has_lobby_id && request.lobby_id != 0 ? request.lobby_id : GBE_GenerateDotaLobbyId();
                s.owner_steam_id = local_steam_id;
                s.owner_account_id = local_account_id;
                s.owner_name = local_name;
                s.owner_team = GBE_kDotaTeamGoodGuys;
                s.owner_slot = 1u;
                s.game_mode = 2u;
                s.server_region = 15u;
                s.allow_spectating = true;
                s.bot_difficulty_dire = 4u;
                s.room_name = "Lobby";
            } else if (request.has_lobby_id && request.lobby_id != 0) {
                s.lobby_id = request.lobby_id;
            }

            if (matched_generic_lobby) {
                s.generic_lobby_id = matched_generic_lobby_id.ConvertToUint64();
                s.room_name = matched_lobby.room_name;
                s.game_mode = matched_lobby.game_mode;
                s.server_region = matched_lobby.server_region;
                s.lan = matched_lobby.lan;
                s.lan_host_ping_location = matched_lobby.lan_host_ping_location;
                s.pass_key = matched_lobby.pass_key;
                s.owner_account_id = matched_lobby.owner_account_id;
                s.owner_name = matched_lobby.owner_name;
                if (matched_lobby.owner_steam_id != 0ull)
                    s.owner_steam_id = matched_lobby.owner_steam_id;
                s.owner_team = matched_lobby.owner_team;
                s.owner_slot = matched_lobby.owner_slot;
                s.members = matched_lobby.members;

                GBE_DotaLobbyMemberState owner_member{};
                owner_member.steam_id = s.owner_steam_id;
                owner_member.account_id = s.owner_account_id;
                owner_member.team = s.owner_team;
                owner_member.slot = s.owner_slot;
                owner_member.hero_id = s.owner_hero_id;
                owner_member.connected = s.owner_connected || s.state == 3u;
                owner_member.name = s.owner_name;
                GBE_UpsertDotaLobbyMember(s.members, owner_member);
            }

            GBE_DotaLobbyMemberState local_member{};
            local_member.steam_id = local_steam_id;
            local_member.account_id = local_account_id;
            local_member.team = GBE_kDotaTeamPlayerPool;
            local_member.slot = 0u;
            local_member.connected = false;
            local_member.name = local_name;
            GBE_UpsertDotaLobbyMember(s.members, local_member);

            if (!matched_generic_lobby && request.has_pass_key)
                s.pass_key = request.pass_key;
        },
        /*allow_client_override=*/true);

    if (matched_generic_lobby) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking)
            steam_client->steam_matchmaking->JoinLobby(matched_generic_lobby_id);
        SyncSettingsLobbyFromGenericLobby(joined, "7044_join_generic");
        for (const GBE_DotaLobbyMemberState &member : matched_lobby.members) {
            if (member.steam_id == local_steam_id) {
                seen_local_in_generic_lobby_ = true;
                break;
            }
        }
    }

    GetDotaSessionHub().ClearPostGameChannel();
    PublishPracticeLobbyLocalMemberData("7044_join");

    std::string response_24;
    if (!BuildAuthoritativePracticeLobbyCacheSubscribed(joined, GetLobbyOwnerName(), response_24))
        return true;

    std::string response_7113;
    if (send_join_response && !GBE_BuildDotaPracticeLobbyJoinResponsePayload(has_request_job, request_job_id, 0u, response_7113))
        return true;

    RecordLobbyCacheSubscriptionState(response_24, delivery.wrapped ? "7044_join_wrapped" : "7044_join_direct");
    if (!SendGcPacket(delivery, GBE_kDotaCacheSubscribed, response_24))
        return true;
    if (send_join_response && !SendGcPacket(delivery, GBE_kDotaPracticeLobbyJoinResponse, response_7113))
        return true;

    return true;
}

bool DotaGcCoordinator::HandleInviteToLobbyRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaInviteToLobbyRequest request{};
    if (!GBE_ParseDotaInviteToLobbyBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    const DotaLobbyState lobby = CurrentLobby();
    const uint64 dota_lobby_id = lobby.lobby_id;
    const CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking && generic_lobby_id.IsLobby() && request.steam_id != 0) {
        (void)steam_client->steam_matchmaking->SendLobbySnapshotToUserForDotaInvite(generic_lobby_id, CSteamID((uint64)request.steam_id));
        (void)steam_client->steam_matchmaking->InviteUserToLobby(generic_lobby_id, CSteamID((uint64)request.steam_id));
    }

    std::string response_4502;
    if (!GBE_BuildDotaInvitationCreatedPayload(dota_lobby_id, request.steam_id, false, response_4502))
        return true;

    SendGcPacket(delivery, GBE_kGCInvitationCreated, response_4502);
    return true;
}

bool DotaGcCoordinator::HandleLobbyInviteResponseRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaLobbyInviteResponseRequest request{};
    if (!GBE_ParseDotaLobbyInviteResponseBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    CSteamID matched_generic_lobby_id = k_steamIDNil;
    DotaLobbyState matched_lobby{};
    bool matched_generic_lobby = request.has_lobby_id && request.lobby_id != 0 &&
        FindGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept");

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
            matched_generic_lobby = FindGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept_local_find");
        }
    }

    auto send_invite_cleanup = [&]() {
        std::string response_remove_2011;
        if (request.has_lobby_id && request.lobby_id != 0 &&
            GBE_BuildDotaRemoveLobbyInvitePayload(request.lobby_id, LocalSteamId64(), response_remove_2011)) {
            SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, response_remove_2011);
        }

        std::string response_25;
        if (GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(4u, LocalSteamId64(), response_25)) {
            SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25);
        }
    };

    if (request.has_accept && !request.accept) {
        send_invite_cleanup();
        return true;
    }

    std::string join_body;
    if (request.has_lobby_id)
        GBE_AppendProtoVarIntField(join_body, 1u, request.lobby_id);

    if (!HandlePracticeLobbyJoinRequest(join_body, delivery, false, 0u, false))
        return false;

    send_invite_cleanup();
    return true;
}

bool DotaGcCoordinator::HandleFriendLobbyInviteMessage(Common_Message *msg)
{
    if (!msg || !msg->has_friend_messages() || msg->friend_messages().type() != Friend_Messages::LOBBY_INVITE)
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
    if (dota_lobby_id == 0)
        return true;

    uint64 owner_steam_id = GBE_ParseUint64OrZero(steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerSteamIdKey));
    if (owner_steam_id == 0)
        owner_steam_id = msg->source_id();
    const uint64 inviter_steam_id = msg->source_id() != 0 ? msg->source_id() : owner_steam_id;

    const char *owner_name_value = steam_client->steam_matchmaking->GetLobbyData(generic_lobby_id, GBE_kDotaGenericLobbyOwnerNameKey);
    const std::string owner_name = (owner_name_value && owner_name_value[0] != '\0') ? std::string(owner_name_value) : std::string("Lobby Host");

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

    std::string invite_24;
    if (GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
            dota_lobby_id, inviter_steam_id, LocalSteamId64(), inviter_name, invite_members, invite_24)) {
        host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, invite_24);
    }
    return true;
}

bool DotaGcCoordinator::HandleNetworkLobbyInviteMessage(Common_Message *msg)
{
    if (!msg || !msg->has_steam_messages() || msg->steam_messages().type() != Steam_Messages::FRIEND_CHAT)
        return false;

    const std::string &message = msg->steam_messages().message();
    if (!GBE_IsDotaLobbyInviteCacheSubscribedPayload(message))
        return false;

    host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, message);
    return true;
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
            s.state = 3u;
            s.game_state = 6u;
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
            s.abandon_postgame_active = true;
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
        lobby = MutateAuthoritativeLobby("7004_signout_post_game", [](DotaLobbyState &s) {
            if (s.game_state < 6u)
                s.game_state = 6u;
            if (s.state < 2u)
                s.state = 2u;
        });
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

bool DotaGcCoordinator::HandlePracticeLobbyLeaveRequest(const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return true;

    if (lobby.state == 2u)
        return true;

    const uint64 lobby_id = lobby.lobby_id;
    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25))
        return true;

    if (!SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25))
        return true;

    ResetGcMemory("7040_leave", true, false);
    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbyLaunchRequest(
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0)
        return true;

    if (delivery.wrapped && delivery.outer_session_field_raw.empty())
        return true;

    ResetPracticeLobbyLaunchPeripheralState();

    const uint32 launch_ip = initial_lobby.lan
        ? ResolvePreferredLanServerIp()
        : (network_ ? network_->getOwnIP() : 0u);
    const std::string launch_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(launch_ip);

    const DotaLobbyState launched = MutateAuthoritativeLobby("7041_launch_init", [&](DotaLobbyState &s) {
        s.match_id = GBE_GenerateDotaMatchId();
        s.server_id = GBE_BuildDotaPracticeLobbyIpServerId(launch_ip);
        if (!launch_connect.empty())
            s.connect = launch_connect;
        s.game_start_time = static_cast<uint32>(std::time(nullptr));
        s.launch_phase = GBE_kDotaLaunchPhaseRequested;
    });

    std::string stage1_message;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(launched, launched.owner_name, stage1_message, true))
        return true;

    if (!SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, stage1_message, {},
                      MakeLobbyStateApplyHook(GBE_kDotaPracticeLobbyDetailsUpdate, 1u, 0u)))
        return true;

    (void)has_request_job;
    (void)request_job_id;
    UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false);
    MaybeQueuePracticeLobbyLaunchPersonaState("#DOTA_RP_INIT", "SERVERSETUP", false, true, "7041_launch_init");
    return true;
}

bool DotaGcCoordinator::SendPracticeLobbyDetailsUpdate(const gc::GcDeliveryContext &delivery, const char *reason)
{
    DotaLobbyState lobby{};
    if (!CaptureCurrentLobbyState(reason ? reason : "details_update", lobby))
        return false;

    std::string response_26;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(lobby, GetLobbyOwnerName(), response_26))
        return false;

    return SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, response_26);
}

bool DotaGcCoordinator::HandlePracticeLobbySetDetailsRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0)
        return true;

    GBE_DotaPracticeLobbyDetailsRequest request{};
    if (!GBE_ParseDotaPracticeLobbySetDetailsBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    MutateAuthoritativeLobby("7046_set_details", [&](DotaLobbyState &s) {
        if (request.has_room_name)
            s.room_name = request.room_name;
        if (request.has_server_region)
            s.server_region = request.server_region;
        if (request.has_lan)
            s.lan = request.lan;
        if (request.has_lan_host_ping_location)
            s.lan_host_ping_location = request.lan_host_ping_location;
        if (request.has_game_mode)
            s.game_mode = request.game_mode;
        if (request.has_bot_difficulty_radiant)
            s.bot_difficulty_radiant = request.bot_difficulty_radiant;
        if (request.has_allow_cheats)
            s.allow_cheats = request.allow_cheats;
        if (request.has_fill_with_bots)
            s.fill_with_bots = request.fill_with_bots;
        if (request.has_allow_spectating)
            s.allow_spectating = request.allow_spectating;
        if (request.has_pass_key)
            s.pass_key = request.pass_key;
        if (request.has_visibility)
            s.visibility = request.visibility;
        if (request.has_bot_difficulty_dire)
            s.bot_difficulty_dire = request.bot_difficulty_dire;
        if (request.has_bot_radiant)
            s.bot_radiant = request.bot_radiant;
        if (request.has_bot_dire)
            s.bot_dire = request.bot_dire;
    });
    PublishPracticeLobbyMetadata("7046_set_details");

    (void)SendPracticeLobbyDetailsUpdate(delivery, "7046");
    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbySetTeamSlotRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0)
        return true;

    GBE_DotaPracticeLobbySetTeamSlotRequest request{};
    if (!GBE_ParseDotaPracticeLobbySetTeamSlotBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    const uint64 local_steam_id = LocalSteamId64();
    const uint32 local_account_id = LocalAccountId();

    MutateAuthoritativeLobby("7047_set_team_slot", [&](DotaLobbyState &s) {
        const bool local_is_owner = (local_steam_id != 0ull && local_steam_id == s.owner_steam_id);
        if (local_is_owner) {
            if (request.has_team)
                s.owner_team = request.team;
            if (request.has_slot)
                s.owner_slot = request.slot;
        }
        bool updated_local_member = false;
        for (GBE_DotaLobbyMemberState &member : s.members) {
            if (member.steam_id != local_steam_id)
                continue;
            if (request.has_team)
                member.team = request.team;
            if (request.has_slot)
                member.slot = request.slot;
            if (member.name.empty())
                member.name = LocalPlayerName();
            updated_local_member = true;
            break;
        }
        if (!updated_local_member) {
            GBE_DotaLobbyMemberState member{};
            member.steam_id = local_steam_id;
            member.account_id = local_account_id;
            member.team = request.has_team ? request.team : GBE_kDotaTeamPlayerPool;
            member.slot = request.has_slot ? request.slot : 0u;
            member.connected = s.state == 3u;
            member.name = LocalPlayerName();
            GBE_UpsertDotaLobbyMember(s.members, member);
        }
        if (request.has_bot_difficulty) {
            const uint32 bot_team = request.has_team ? request.team : s.owner_team;
            if (GBE_IsDotaDireTeam(bot_team))
                s.bot_difficulty_dire = request.bot_difficulty;
            else
                s.bot_difficulty_radiant = request.bot_difficulty;
        }
    });

    PublishPracticeLobbyLocalMemberData("7047_set_team_slot");

    if (!SendPracticeLobbyDetailsUpdate(delivery, "7047"))
        return true;

    if (has_request_job) {
        std::string response_7055;
        if (GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
            SendGcPacket(delivery, GBE_kDotaPracticeLobbyResponse, response_7055);
        }
    }

    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbyKickRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || lobby.generic_lobby_id == 0)
        return true;

    const uint64 local_steam_id = LocalSteamId64();
    if (local_steam_id != lobby.owner_steam_id)
        return true;

    GBE_DotaPracticeLobbyKickRequest request{};
    if (!GBE_ParseDotaPracticeLobbyKickBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    if (request.account_id == 0u || request.account_id == LocalAccountId())
        return true;

    uint64 kicked_steam_id = 0ull;
    for (const GBE_DotaLobbyMemberState &member : lobby.members) {
        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
        if (member.steam_id != 0ull && member_account_id == request.account_id) {
            kicked_steam_id = member.steam_id;
            break;
        }
    }
    if (kicked_steam_id == 0ull)
        return true;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return true;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!steam_client->steam_matchmaking->KickLobbyMemberForDota(generic_lobby_id, CSteamID((uint64)kicked_steam_id)))
        return true;

    MutateAuthoritativeLobby("7081_kick_member", [&](DotaLobbyState &s) {
        for (GBE_DotaLobbyMemberState &member : s.members) {
            const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
            if (member.steam_id != 0ull && member_account_id == request.account_id) {
                member = GBE_DotaLobbyMemberState{};
                break;
            }
        }
    });

    (void)SendPracticeLobbyDetailsUpdate(delivery, "7081");
    return true;
}

bool DotaGcCoordinator::HandleDestroyLobbyRequest(
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return true;

    if (delivery.wrapped && delivery.outer_session_field_raw.empty())
        return true;

    const uint64 lobby_id = lobby.lobby_id;
    std::string response_25;
    if (!GBE_BuildDotaLobbyCacheUnsubscribedPayload(lobby_id, response_25))
        return true;

    std::string response_8247;
    if (has_request_job && !GBE_BuildDotaDestroyLobbyResponsePayload(request_job_id, response_8247))
        return true;

    ResetGcMemory("8246_destroy", true, true);
    SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25);
    if (has_request_job) {
        SendGcPacket(delivery, GBE_kDotaDestroyLobbyResponse, response_8247);
    }
    return true;
}

bool DotaGcCoordinator::HandleFindTopSourceTVGamesRequest(
    const gc::GcDeliveryContext &delivery,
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
            if (member.account_id == 0)
                continue;
            auto *player_entry = game_entry->add_players();
            player_entry->set_account_id(member.account_id);
            player_entry->set_hero_id(member.hero_id);
            player_entry->set_team_slot(member.slot);
            player_entry->set_team(member.team);
        }
    };

    const DotaLobbyState shared = CurrentLobby();
    if (shared.valid && shared.active && shared.game_state >= 1u && shared.server_id != 0) {
        append_game_entry(shared.game_start_time, shared.server_id, shared.lobby_id, shared.game_mode, shared.match_id, shared.members);
        found_game = true;
    } else {
        const std::vector<DotaLobbyState> snapshots = GetGenericLobbySnapshots("8009_find_top_source_tv");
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
    SendGcPacket(delivery, GBE_kDotaFindTopSourceTVGamesResponse, inner_response);
    return true;
}

bool DotaGcCoordinator::HandleSpectateFriendGameRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    gamecoordinator::dota::CMsgSpectateFriendGame req_proto;
    (void)req_proto.ParseFromArray(request_body.data(), static_cast<int>(request_body.size()));
    const uint64 target_friend_sid = req_proto.steam_id();

    auto lobby_contains_player = [](const DotaLobbyState &lob, uint64 sid) noexcept -> bool {
        if (sid == 0ull)
            return true;
        if (lob.owner_steam_id == sid)
            return true;
        for (const auto &m : lob.members) {
            if (m.steam_id == sid)
                return true;
        }
        return false;
    };

    uint64 spectate_server_steamid = 0;
    const DotaLobbyState shared = CurrentLobby();
    if (shared.valid && shared.active && shared.server_id != 0 && lobby_contains_player(shared, target_friend_sid)) {
        spectate_server_steamid = shared.server_id;
    } else {
        const std::vector<DotaLobbyState> snapshots = GetGenericLobbySnapshots("7073_spectate_friend");
        for (const auto &snap : snapshots) {
            if (snap.active && snap.game_state >= 1u && snap.server_id != 0 &&
                lobby_contains_player(snap, target_friend_sid)) {
                spectate_server_steamid = snap.server_id;
                break;
            }
        }
        if (spectate_server_steamid == 0) {
            for (const auto &snap : snapshots) {
                if (snap.active && snap.game_state >= 1u && snap.server_id != 0) {
                    spectate_server_steamid = snap.server_id;
                    break;
                }
            }
        }
    }

    gamecoordinator::dota::CMsgSpectateFriendGameResponse resp_proto;
    resp_proto.set_server_steamid(spectate_server_steamid);
    std::string inner_response;
    const uint64 reply_job = has_request_job ? request_job_id : 0xFFFFFFFFFFFFFFFFULL;
    GBE_BuildDotaJobReplyPayload(7074u, reply_job, resp_proto.SerializeAsString(), inner_response);
    SendGcPacket(delivery, 7074u, inner_response);
    return true;
}

bool DotaGcCoordinator::HandleWatchGameRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    gamecoordinator::dota::CMsgWatchGame req_proto;
    (void)req_proto.ParseFromArray(request_body.data(), static_cast<int>(request_body.size()));
    uint64 watch_server_steamid = req_proto.server_steamid();
    const uint64 requested_lobby_id = req_proto.lobby_id();

    uint32 source_tv_addr = 0;
    uint32 source_tv_port = 27020;
    bool has_explicit_tv_port = false;
    uint64 tv_secret_code = 0;
    std::string connect_str;

    const DotaLobbyState shared = CurrentLobby();
    const bool shared_matches =
        shared.valid && shared.active && !shared.connect.empty() &&
        ((watch_server_steamid == 0 && requested_lobby_id == 0) ||
         (watch_server_steamid != 0 && shared.server_id == watch_server_steamid) ||
         (requested_lobby_id != 0 && shared.lobby_id == requested_lobby_id));

    if (shared_matches) {
        connect_str = shared.connect;
        tv_secret_code = shared.tv_secret_code;
        if (watch_server_steamid == 0)
            watch_server_steamid = shared.server_id;
        if (shared.tv_port != 0) {
            source_tv_port = shared.tv_port;
            has_explicit_tv_port = true;
        }
    } else {
        const std::vector<DotaLobbyState> snapshots = GetGenericLobbySnapshots("7091_watch_game");
        const DotaLobbyState *chosen = nullptr;
        for (const auto &snap : snapshots) {
            if (!snap.active || snap.game_state < 1u || snap.server_id == 0 || snap.connect.empty())
                continue;
            if ((watch_server_steamid != 0 && snap.server_id == watch_server_steamid) ||
                (requested_lobby_id != 0 && snap.lobby_id == requested_lobby_id)) {
                chosen = &snap;
                break;
            }
            if (!chosen)
                chosen = &snap;
        }
        if (chosen) {
            connect_str = chosen->connect;
            if (watch_server_steamid == 0)
                watch_server_steamid = chosen->server_id;
            if (chosen->tv_secret_code != 0)
                tv_secret_code = chosen->tv_secret_code;
            if (chosen->tv_port != 0) {
                source_tv_port = chosen->tv_port;
                has_explicit_tv_port = true;
            }
        }
    }

    if (!connect_str.empty()) {
        source_tv_addr = ParseDotaConnectEndpointIPv4(connect_str);
        if (!has_explicit_tv_port) {
            const std::string first_ep = GBE_GetDotaPracticeLobbyFirstConnectEndpoint(connect_str);
            const size_t colon = first_ep.find(':');
            if (colon != std::string::npos) {
                const unsigned long game_port = std::strtoul(first_ep.c_str() + colon + 1, nullptr, 10);
                if (game_port > 0ul && game_port <= 65530ul)
                    source_tv_port = static_cast<uint32>(game_port + 5ul);
            }
        }
    }

    {
        gamecoordinator::dota::CMsgWatchGameResponse pending_proto;
        pending_proto.set_watch_game_result(0u);
        std::string pending_inner;
        const uint64 pending_reply_job = has_request_job ? request_job_id : 0xFFFFFFFFFFFFFFFFULL;
        GBE_BuildDotaJobReplyPayload(7092u, pending_reply_job, pending_proto.SerializeAsString(), pending_inner);
        SendGcPacket(delivery, 7092u, pending_inner);
    }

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
        SendGcPacket(delivery, 7092u, ready_inner);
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

} // namespace dota
} // namespace gbe
