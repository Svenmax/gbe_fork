#ifndef GBE_DOTA_SESSION_STATE_H
#define GBE_DOTA_SESSION_STATE_H

#include "steam/steamtypes.h"
#include <string>
#include <vector>

struct GBE_DotaLobbyMemberState {
    uint64 steam_id{};
    uint32 account_id{};
    uint32 team{};
    uint32 slot{};
    uint32 hero_id{};
    bool connected{};
    uint32 leaver_status{}; // 0=NONE, 1=DISCONNECTED, 5=ABANDONED, etc.
    std::string name;
};

enum : uint32 {
    GBE_kDotaLaunchPhaseNone        = 0u,
    GBE_kDotaLaunchPhaseRequested   = 1u,
    GBE_kDotaLaunchPhaseSetupSynced = 2u,
    GBE_kDotaLaunchPhaseRunQueued   = 3u,
};

inline const char *GBE_DescribeDotaLaunchPhase(uint32 phase) noexcept {
    switch (phase) {
        case GBE_kDotaLaunchPhaseRequested:   return "requested";
        case GBE_kDotaLaunchPhaseSetupSynced: return "serversetup_synced";
        case GBE_kDotaLaunchPhaseRunQueued:   return "run_queued";
        default:                              return "none";
    }
}

namespace gbe {
namespace dota {

// Single authoritative in-process Dota 2 lobby state owned by DotaSessionHub.
// Shared directly (under lock) between Client GC, Server GC, and LAN P2P Reconnect,
// eliminating duplicate per-instance GBE_LocalLobby structs and manual Publish/Restore copies.
struct DotaLobbyState {
    bool valid{};
    bool active{};
    uint64 lobby_id{};
    uint64 generic_lobby_id{};
    bool has_chat_channel{};
    uint64 chat_channel_id{};
    std::string chat_channel_name;
    uint32 chat_channel_type{};
    std::string room_name;
    uint32 game_mode{};
    uint32 server_region{};
    bool lan{};
    std::string lan_host_ping_location;
    bool allow_cheats{};
    bool fill_with_bots{};
    bool allow_spectating{};
    uint32 visibility{};
    uint32 bot_difficulty_radiant{};
    uint32 bot_difficulty_dire{};
    uint64 bot_radiant{};
    uint64 bot_dire{};
    uint32 state{};
    uint32 game_state{};
    uint64 match_id{};
    uint64 server_id{};
    uint64 owner_steam_id{};
    uint32 owner_account_id{};
    std::string owner_name;
    std::string connect;
    uint32 game_start_time{};
    uint32 owner_team{};
    uint32 owner_slot{};
    uint32 owner_hero_id{};
    bool owner_connected{};
    std::vector<GBE_DotaLobbyMemberState> members;
    uint32 launch_phase{};
    bool launch_4511_seen{};
    bool has_broadcast_channel{};
    uint32 broadcast_channel_id{};
    std::string broadcast_country_code;
    std::string broadcast_description;
    std::string broadcast_language_code;
    std::string pass_key;
    uint64 tv_secret_code{};
    uint32 tv_port{};
    bool has_cache_version{};
    uint64 cache_version{};
    bool has_cache_service_id{};
    uint32 cache_service_id{};
    std::vector<uint32> cache_service_list;
    bool has_cache_sync_version{};
    uint64 cache_sync_version{};
    bool abandon_postgame_active{};
    uint64 abandon_pre_postgame_chat_channel_id{};
    bool pending_leave_after_7040{};
    uint64 pending_leave_lobby_id{};
};

// Valve's CDOTAGCClientSystem::OnLobbySOChanged auto-sends k_EMsgGCAbandonCurrentGame(7035)
// whenever it receives a LAN Practice CSODOTALobby with game_state != 0 while
// leader_id == LocalSteamID and IVEngineClient2::IsInGame() is still false (before client signon
// finishes receiving the initial full uncompressed entity snapshot).
// On a Listen Server, server.dll enters WAIT_FOR_PLAYERS_TO_LOAD (state=2, game_state=1) before
// client.dll completes signon (especially on Match 2+ when Panorama EconItemSearch runs during
// level load). Defer pushing runtime CSODOTALobby SO updates (msg 24/26) to the local host client
// until HERO_SELECTION (game_state >= 2, entered only after PR:OnFullyJoinedServer when IsInGame()
// is guaranteed true).
inline bool ShouldDeferLanOwnerPreHeroSelectionLobbyPush(
    const DotaLobbyState &lobby,
    uint64 target_client_steam_id) noexcept {
    return lobby.active &&
           lobby.lan &&
           lobby.match_id != 0ull &&
           lobby.state == 2u &&
           lobby.game_state >= 1u &&
           lobby.game_state < 2u &&
           target_client_steam_id != 0ull &&
           lobby.owner_steam_id != 0ull &&
           target_client_steam_id == lobby.owner_steam_id;
}

// Defense-in-depth: ignore a spurious pre-HERO_SELECTION (state=2, game_state < 2) client 7035
// emitted during local LAN host signon while the in-process listen server is actively hosting
// this lobby and the host player is still marked connected. If the host actually disconnects
// from the server and clicks Abandon at the dashboard during WAIT_FOR_PLAYERS_TO_LOAD,
// OnClientDisconnected / 7034 sets owner_connected=false, so legitimate abandons still proceed.
inline bool ShouldIgnoreSpuriousLanOwnerSignonAbandon(
    const DotaLobbyState &lobby,
    bool is_server,
    uint64 local_steam_id,
    bool peer_has_active_server_lobby) noexcept {
    return !is_server &&
           peer_has_active_server_lobby &&
           lobby.active &&
           lobby.lobby_id != 0ull &&
           lobby.lan &&
           lobby.state == 2u &&
           lobby.game_state < 2u &&
           lobby.owner_connected &&
           local_steam_id != 0ull &&
           lobby.owner_steam_id != 0ull &&
           local_steam_id == lobby.owner_steam_id;
}

// Resolves the persona name written into CSODOTALobbyStatic (type 2014) for a lobby slot.
// Dota 2's CDOTAChat::UpdateParticipantList (channel_type == 3, DOTAChannelType_Lobby)
// populates the room chat member list directly from 2014.members[idx].name rather than 7010.
// Tombstone slots (steam_id == 0) remain empty; active members never emit an empty string.
inline std::string ResolveStaticLobbyMemberName(
    const GBE_DotaLobbyMemberState &member,
    uint64 owner_steam_id,
    const std::string &owner_name,
    const std::string &live_persona_name = std::string()) {
    if (member.steam_id == 0ull)
        return std::string();

    if (!member.name.empty() && member.name != "Lobby Host")
        return member.name;

    if (!live_persona_name.empty() && live_persona_name != "Unknown User")
        return live_persona_name;

    if (owner_steam_id != 0ull && member.steam_id == owner_steam_id && !owner_name.empty())
        return owner_name;

    if (!member.name.empty())
        return member.name;

    return std::to_string(member.steam_id);
}

} // namespace dota
} // namespace gbe

using GBE_SharedDotaLobbyState = ::gbe::dota::DotaLobbyState;

struct GBE_DotaServerHelloContext {
    bool valid{};
    uint32 active_version{};
    uint32 min_allowed_version{};
    uint64 compatibility_value{};
    uint32 universe{};
    uint64 source_job_id{};
    bool has_source_job{};
    uint64 client_steam_id{};
    bool has_client_steam_id{};
    int32 client_session_id{};
    bool has_client_session_id{};
    uint32 source_app_id{};
    bool has_source_app_id{};
    uint32 gc_msg_src{};
    bool has_gc_msg_src{};
    uint32 gc_dir_index_source{};
    bool has_gc_dir_index_source{};
};

#endif // GBE_DOTA_SESSION_STATE_H
