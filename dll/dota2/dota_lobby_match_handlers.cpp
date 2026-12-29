// Practice room commands and their matchmaking and GC side effects.
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_lobby_kv.h"
#include "dota2/dota_lobby_service.h"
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

namespace {

constexpr uint32 kDotaJoinResultIncorrectPassword = 6u;

} // namespace

bool DotaGcCoordinator::HandlePracticeLobbyCreateRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    uint64 request_job_id)
{
    ResetGcMemory("7038_create", true, true);

    GBE_DotaPracticeLobbyCreateRequest request{};
    if (!GBE_ParseDotaPracticeLobbyCreateBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        request = {};
    auto created = lobby::Create(GBE_GenerateDotaLobbyId(), {LocalSteamId64(), LocalAccountId(), LocalPlayerName()}, request);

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
    if (!BuildCurrentPracticeLobbyCacheSubscribedTemplateReplay(GetLobbyOwnerName(created), response_24)) {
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
            lobby::CountPlayers(snapshot),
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
            lobby::CountPlayers(snapshot),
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
            lobby::Join(s, {local_steam_id, local_account_id, local_name}, request,
                        matched_generic_lobby ? &matched_lobby : nullptr);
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
    if (!BuildAuthoritativePracticeLobbyCacheSubscribed(joined, response_24))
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
    DotaLobbyState launched = CurrentLobby();
    if (!match::CanLaunch(launched))
        return true;

    if (delivery.wrapped && delivery.outer_session_field_raw.empty())
        return true;

    ResetPracticeLobbyLaunchPeripheralState();

    const uint32 launch_ip = launched.lan
        ? ResolvePreferredLanServerIp()
        : (network_ ? network_->getOwnIP() : 0u);
    const std::string launch_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(launch_ip);

    launched.match_id = GBE_GenerateDotaMatchId();
    launched.server_id = GBE_BuildDotaPracticeLobbyIpServerId(launch_ip);
    if (!launch_connect.empty())
        launched.connect = launch_connect;
    launched.game_start_time = static_cast<uint32>(std::time(nullptr));
    match::BeginSetup(launched);

    std::string stage1_message;
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(launched, stage1_message, true))
        return true;

    if (!SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, stage1_message, {}, [this, launched = std::move(launched)] {
            MutateAuthoritativeLobby("7041_launch_init", [&](DotaLobbyState &s) {
                s.match_id = launched.match_id;
                s.server_id = launched.server_id;
                s.connect = launched.connect;
                s.game_start_time = launched.game_start_time;
                match::BeginSetup(s);
            });
            ReapplyPracticeLobbyLaunchRichPresence("7041_launch_init");
        }))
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
    if (!BuildAuthoritativePracticeLobbyDetailsUpdate(std::move(lobby), response_26))
        return false;

    return SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, response_26);
}

bool DotaGcCoordinator::HandlePracticeLobbySetDetailsRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaPracticeLobbyDetailsRequest request{};
    if (!GBE_ParseDotaPracticeLobbySetDetailsBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    bool accepted = false;
    auto updated = GetDotaSessionHub().TryMutateLobby("7046_set_details", is_server_, &host_, [&](DotaLobbyState &s) {
        accepted = s.active && s.lobby_id && (!request.lobby_id || s.lobby_id == request.lobby_id);
        return accepted && lobby::ApplyDetails(s, request);
    });
    if (!accepted)
        return true;
    if (updated) {
        OnLobbyCommitted(*updated, "7046_set_details", false);
        PublishPracticeLobbyMetadata("7046_set_details");
    }

    // A repeated request still receives its 26, without another LAN broadcast.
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

    const lobby::Player local{local_steam_id, local_account_id, LocalPlayerName()};
    MutateAuthoritativeLobby("7047_set_team_slot", [&](DotaLobbyState &s) {
        lobby::SetSlot(s, local, request);
    });

    if (initial_lobby.owner_steam_id == local_steam_id)
        PublishPracticeLobbyMetadata("7047_set_team_slot");
    else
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

    const auto kicked_steam_id = lobby::FindPlayer(lobby, request.account_id);
    if (kicked_steam_id == 0ull)
        return true;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return true;

    CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);
    if (!steam_client->steam_matchmaking->KickLobbyMemberForDota(generic_lobby_id, CSteamID((uint64)kicked_steam_id)))
        return true;

    MutateAuthoritativeLobby("7081_kick_member", [&](DotaLobbyState &s) {
        lobby::VacateSlot(s, kicked_steam_id);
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

} // namespace dota
} // namespace gbe
