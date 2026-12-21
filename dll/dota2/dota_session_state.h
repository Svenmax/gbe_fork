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

struct GBE_SharedDotaLobbyState {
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
    bool has_cache_version{};
    uint64 cache_version{};
    bool has_cache_service_id{};
    uint32 cache_service_id{};
    std::vector<uint32> cache_service_list;
    bool has_cache_sync_version{};
    uint64 cache_sync_version{};
};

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
