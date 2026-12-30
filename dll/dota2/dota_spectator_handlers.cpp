// SourceTV discovery, spectating and watch responses.
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_lobby_kv.h"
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

} // namespace dota
} // namespace gbe
