#ifndef GBE_DOTA_GC_TYPES_H
#define GBE_DOTA_GC_TYPES_H

#include "dll/steam_game_coordinator.h"
#include "diag/gbe_diag_log.h"
#include <cstdarg>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

inline constexpr int GC_MIN_VERSION = 20091217;
inline constexpr uint32 GBE_kProtoMask = 0x80000000u;
inline constexpr uint32 GBE_kEMsgClientToGC = 5452u;
inline constexpr uint32 GBE_kEMsgClientFromGC = 5453u;
inline constexpr uint32 GBE_kEMsgGCClientHello = 4006u;
inline constexpr uint32 GBE_kEMsgGCServerHello = 4007u;
inline constexpr uint32 GBE_kEMsgGCClientWelcome = 4004u;
inline constexpr uint32 GBE_kGCInvitationCreated = 4502u;
inline constexpr uint32 GBE_kGCInviteToLobby = 4512u;
inline constexpr uint32 GBE_kGCLobbyInviteResponse = 4513u;
inline constexpr uint32 GBE_kDotaAppId = 570u;
inline constexpr uint32 GBE_kCsgoAppId = 730u;
inline constexpr uint32 GBE_kDotaCacheSubscribed = 24u;
inline constexpr uint32 GBE_kDotaCacheUnsubscribed = 25u;
inline constexpr uint32 GBE_kDotaPracticeLobbyDetailsUpdate = 26u;
inline constexpr uint32 GBE_kDotaCacheSubscriptionCheck = 27u;
inline constexpr uint32 GBE_kDotaCacheSubscriptionRefresh = 28u;
inline constexpr uint32 GBE_kDotaCacheSubscribedUpToDate = 29u;
inline constexpr uint32 GBE_kDotaGameMatchSignOut = 7004u;
inline constexpr uint32 GBE_kDotaGameMatchSignOutResponse = 7005u;
inline constexpr uint32 GBE_kDotaJoinChatChannel = 7009u;
inline constexpr uint32 GBE_kDotaJoinChatChannelResponse = 7010u;
inline constexpr uint32 GBE_kDotaOtherJoinedChannel = 7013u;
inline constexpr uint32 GBE_kDotaOtherLeftChannel = 7014u;
inline constexpr uint32 GBE_kDotaAbandonCurrentGame = 7035u;
inline constexpr uint32 GBE_kDotaLeaverDetected = 7072u;
inline constexpr uint32 GBE_kDotaSubmitPlayerReportV2 = 7082u;
inline constexpr uint32 GBE_kDotaSubmitPlayerReportResponseV2 = 7083u;
inline constexpr uint32 GBE_kDotaGameMatchSignOutPermissionRequest = 7381u;
inline constexpr uint32 GBE_kDotaGameMatchSignOutPermissionResponse = 7382u;
inline constexpr uint32 GBE_kDotaLobbyAdditionalAccountData = 8869u;
inline constexpr uint32 GBE_kDotaPracticeLobbyCreate = 7038u;
inline constexpr uint32 GBE_kDotaPracticeLobbyLeave = 7040u;
inline constexpr uint32 GBE_kDotaPracticeLobbyLaunch = 7041u;
inline constexpr uint32 GBE_kDotaPracticeLobbyJoin = 7044u;
inline constexpr uint32 GBE_kDotaPracticeLobbySetDetails = 7046u;
inline constexpr uint32 GBE_kDotaPracticeLobbySetTeamSlot = 7047u;
inline constexpr uint32 GBE_kDotaPracticeLobbyResponse = 7055u;
inline constexpr uint32 GBE_kDotaPracticeLobbyKick = 7081u;
inline constexpr uint32 GBE_kDotaPopup = 7102u;
inline constexpr uint32 GBE_kDotaFriendPracticeLobbyListRequest = 7111u;
inline constexpr uint32 GBE_kDotaFriendPracticeLobbyListResponse = 7112u;
inline constexpr uint32 GBE_kDotaPracticeLobbyJoinResponse = 7113u;
inline constexpr uint32 GBE_kDotaLeaveChatChannel = 7272u;
inline constexpr uint32 GBE_kDotaChatMessage = 7273u;
inline constexpr uint32 GBE_kDotaPracticeLobbyJoinBroadcastChannel = 7149u;
inline constexpr uint32 GBE_kDotaLobbyUpdateBroadcastChannelInfo = 7367u;
inline constexpr uint32 GBE_kDotaDestroyLobbyRequest = 8246u;
inline constexpr uint32 GBE_kDotaDestroyLobbyResponse = 8247u;
inline constexpr uint32 GBE_kDotaPracticeLobbyCloseBroadcastChannel = 8054u;
inline constexpr uint32 GBE_kDotaFindTopSourceTVGames = 8009u;
inline constexpr uint32 GBE_kDotaFindTopSourceTVGamesResponse = 8010u;
inline constexpr uint32 GBE_kDotaLobbyList = 8011u;
inline constexpr uint32 GBE_kDotaLobbyListResponse = 8012u;
inline constexpr uint32 GBE_kDotaSOUpdateMultiple = 6146u;
inline constexpr uint32 GBE_kDotaAddSocket = 1087u;
inline constexpr uint32 GBE_kDotaAddSocketResponse = 1090u;
inline constexpr uint32 GBE_kDotaSetItemStyle = 2577u;
inline constexpr uint32 GBE_kDotaSetItemStyleResponse = 2578u;
inline constexpr uint32 GBE_kDotaUnlockItemStyle = 2571u;
inline constexpr uint32 GBE_kDotaUnlockItemStyleResponse = 2572u;
inline constexpr size_t GBE_kDotaWelcomeInnerBodyOffset = 48u;
inline constexpr uint64 GBE_kDotaLobbyDetailsTimestamp = 0x0069E7F5C567E78Bull;
inline constexpr uint32 GBE_kDotaLobbyField128Value = 1776809986u;
inline constexpr uint32 GBE_kDotaTeamGoodGuys = 0u;
inline constexpr uint32 GBE_kDotaTeamBadGuys = 1u;
inline constexpr uint32 GBE_kDotaTeamPlayerPool = 4u;
inline constexpr const char *GBE_kDotaGenericLobbyMarkerKey = "gbe_dota_practice_lobby";
inline constexpr const char *GBE_kDotaGenericLobbyMarkerValue = "1";
inline constexpr const char *GBE_kDotaGenericLobbyDotaLobbyIdKey = "gbe_dota_lobby_id";
inline constexpr const char *GBE_kDotaGenericLobbyRoomNameKey = "gbe_dota_room_name";
inline constexpr const char *GBE_kDotaGenericLobbyGameModeKey = "gbe_dota_game_mode";
inline constexpr const char *GBE_kDotaGenericLobbyServerRegionKey = "gbe_dota_server_region";
inline constexpr const char *GBE_kDotaGenericLobbyLanPingKey = "gbe_dota_lan_ping";
inline constexpr const char *GBE_kDotaGenericLobbyPassKeyKey = "gbe_dota_pass_key";
inline constexpr const char *GBE_kDotaGenericLobbyAllowCheatsKey = "gbe_dota_allow_cheats";
inline constexpr const char *GBE_kDotaGenericLobbyFillWithBotsKey = "gbe_dota_fill_with_bots";
inline constexpr const char *GBE_kDotaGenericLobbyAllowSpectatingKey = "gbe_dota_allow_spectating";
inline constexpr const char *GBE_kDotaGenericLobbyVisibilityKey = "gbe_dota_visibility";
inline constexpr const char *GBE_kDotaGenericLobbyBotDifficultyRadiantKey = "gbe_dota_bot_diff_radiant";
inline constexpr const char *GBE_kDotaGenericLobbyBotDifficultyDireKey = "gbe_dota_bot_diff_dire";
inline constexpr const char *GBE_kDotaGenericLobbyBotRadiantKey = "gbe_dota_bot_radiant";
inline constexpr const char *GBE_kDotaGenericLobbyBotDireKey = "gbe_dota_bot_dire";
inline constexpr const char *GBE_kDotaGenericLobbyOwnerSteamIdKey = "gbe_dota_owner_steam_id";
inline constexpr const char *GBE_kDotaGenericLobbyOwnerAccountIdKey = "gbe_dota_owner_account_id";
inline constexpr const char *GBE_kDotaGenericLobbyOwnerNameKey = "gbe_dota_owner_name";
inline constexpr const char *GBE_kDotaGenericLobbyStateKey = "gbe_dota_state";
inline constexpr const char *GBE_kDotaGenericLobbyGameStateKey = "gbe_dota_game_state";
inline constexpr const char *GBE_kDotaGenericLobbyMatchIdKey = "gbe_dota_match_id";
inline constexpr const char *GBE_kDotaGenericLobbyServerIdKey = "gbe_dota_server_id";

inline constexpr const char *GBE_kDotaGenericLobbyConnectKey = "gbe_dota_connect";
inline constexpr const char *GBE_kDotaGenericLobbyGameStartTimeKey = "gbe_dota_game_start_time";
inline constexpr const char *GBE_kDotaGenericLobbyTvSecretCodeKey = "gbe_dota_tv_secret_code";
inline constexpr const char *GBE_kDotaGenericLobbyTvPortKey = "gbe_dota_tv_port";
inline constexpr const char *GBE_kDotaGenericLobbyMemberTeamKey = "gbe_dota_member_team";
inline constexpr const char *GBE_kDotaGenericLobbyMemberSlotKey = "gbe_dota_member_slot";
inline constexpr const char *GBE_kDotaGenericLobbyMemberHeroKey = "gbe_dota_member_hero";
inline constexpr const char *GBE_kDotaGenericLobbyMemberConnectedKey = "gbe_dota_member_connected";
inline constexpr const char *GBE_kDotaGenericLobbyMemberNameKey = "gbe_dota_member_name";

inline constexpr uint32 GBE_kSteamGamesPlayedWithDataBlob = 5410u;
inline constexpr uint32 GBE_kSteamAuthList = 5432u;
inline constexpr uint32 GBE_kSteamPersonaState = 766u;
inline constexpr uint32 GBE_kSteamTicketAuthComplete = 5429u;
inline constexpr uint32 GBE_kDotaConductScore = 12000u;
inline constexpr uint32 GBE_kDotaBehaviorLevel = 5u;
inline constexpr uint32 GBE_kDotaPlusOriginalStartDate = 1522540800u; // 2018-04-01 (Plus launch era)
inline constexpr uint32 GBE_kDotaPlusFlags = 1u;
inline constexpr uint32 GBE_kDotaPlusStatusActive = 1u;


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

struct GBE_DotaGenericLobbyEntry {
    CSteamID generic_lobby_id{};
    uint64 dota_lobby_id{};
    uint32 owner_account_id{};
    std::string owner_name;
    std::string room_name;
    uint32 game_mode{};
    uint32 server_region{};
    std::string lan_host_ping_location;
    std::string pass_key;
    uint32 player_count{};
    uint32 max_player_count{};
};


enum : uint32 {
    GBE_kDotaLaunchPhaseNone = 0u,
    GBE_kDotaLaunchPhaseRequested = 1u,
    GBE_kDotaLaunchPhaseSetupSynced = 2u,
    GBE_kDotaLaunchPhaseRunQueued = 3u,
};

inline const char *GBE_DescribeDotaLaunchPhase(uint32 phase)
{
    switch (phase) {
        case GBE_kDotaLaunchPhaseRequested:
            return "requested";
        case GBE_kDotaLaunchPhaseSetupSynced:
            return "serversetup_synced";
        case GBE_kDotaLaunchPhaseRunQueued:
            return "run_queued";
        default:
            return "none";
    }
}


#pragma pack( push, 1 )
//-----------------------------------------------------------------------------
// Purpose: Header for messages from a client or gameserver to or from the GC
//-----------------------------------------------------------------------------
struct GCMsgHdr_t
{
    uint32  m_eMsg;                     // The message type
    uint64  m_ulSteamID;                // User's SteamID
};

//-----------------------------------------------------------------------------
// Purpose: Header for messages from a client or gameserver to or from the GC
//          That contains source and destination jobs for the purpose of
//          replying messages.
//-----------------------------------------------------------------------------
struct GCMsgHdrEx_t
{
    uint32  m_eMsg;                     // The message type
    uint64  m_ulSteamID;                // User's SteamID
    uint16  m_nHdrVersion;
    JobID_t m_JobIDTarget;
    JobID_t m_JobIDSource;
};

struct ProtoBufMsgHeader_t
{
    uint32          m_EMsgFlagged;          // High bit should be set to indicate this message header type is in use.  The rest of the bits indicate message type.
    uint32          m_cubProtoBufExtHdr;    // Size of the extended header which is a serialized protobuf object.  Indicates where it ends and the serialized body protobuf begins.
};
#pragma pack(pop)

template <class T>
inline void ser_var(std::string &buf, const T &input)
{
    buf.append(reinterpret_cast<const char *>(&input), sizeof(T));
}

inline void ser_varstring(std::string &buf, const std::string &input)
{
    uint16 len = static_cast<uint16>(input.size());
    if (len != 0) {
        ser_var<uint16>(buf, len + 1);
        buf.append(input + '\0');
    } else {
        ser_var<uint16>(buf, 0);
    }
}

template <class T>
inline T deser_var(const char *&p)
{
    T output;
    memcpy(&output, p, sizeof(T));
    p += sizeof(T);
    return output;
}

struct GBE_ProtoFieldView
{
    bool found{};
    uint32 field_number{};
    uint32 wire_type{};
    size_t value_offset{};
    size_t value_size{};
};

struct GBE_DotaHelloContext
{
    bool valid{};
    uint32 version{};
    std::string outer_session_field_raw;
    uint64 source_job_id{};
    bool has_source_job{};
};

struct GBE_DotaServerHelloContext
{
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

struct GBE_DotaWrappedDirectContext
{
    bool valid{};
    uint32 inner_emsg{};
    std::string outer_session_field_raw;
    std::string inner_body_raw;
    uint64 request_job_id{};
    bool has_request_job{};
};

struct GBE_DotaPracticeLobbyDetailsRequest
{
    bool has_lobby_id{};
    uint64 lobby_id{};
    bool has_room_name{};
    std::string room_name;
    bool has_server_region{};
    uint32 server_region{};
    bool has_lan{};
    bool lan{};
    bool has_lan_host_ping_location{};
    std::string lan_host_ping_location;
    bool has_game_mode{};
    uint32 game_mode{};
    bool has_bot_difficulty_radiant{};
    uint32 bot_difficulty_radiant{};
    bool has_allow_cheats{};
    bool allow_cheats{};
    bool has_fill_with_bots{};
    bool fill_with_bots{};
    bool has_allow_spectating{};
    bool allow_spectating{};
    bool has_pass_key{};
    std::string pass_key;
    bool has_visibility{};
    uint32 visibility{};
    bool has_bot_difficulty_dire{};
    uint32 bot_difficulty_dire{};
    bool has_bot_radiant{};
    uint64 bot_radiant{};
    bool has_bot_dire{};
    uint64 bot_dire{};
};

struct GBE_DotaPracticeLobbyCreateRequest
{
    bool has_pass_key{};
    std::string pass_key;
    bool has_lobby_details{};
    GBE_DotaPracticeLobbyDetailsRequest lobby_details;
};

struct GBE_DotaPracticeLobbyJoinRequest
{
    bool has_lobby_id{};
    uint64 lobby_id{};
    bool has_pass_key{};
    std::string pass_key;
};

struct GBE_DotaInviteToLobbyRequest
{
    bool has_steam_id{};
    uint64 steam_id{};
    bool has_client_version{};
    uint32 client_version{};
};

struct GBE_DotaLobbyInviteResponseRequest
{
    bool has_lobby_id{};
    uint64 lobby_id{};
    bool has_accept{};
    bool accept{};
    bool has_client_version{};
    uint32 client_version{};
    bool has_custom_game_crc{};
    uint64 custom_game_crc{};
    bool has_custom_game_timestamp{};
    uint32 custom_game_timestamp{};
};

struct GBE_DotaPracticeLobbySetTeamSlotRequest
{
    bool has_team{};
    uint32 team{};
    bool has_slot{};
    uint32 slot{};
    bool has_bot_difficulty{};
    uint32 bot_difficulty{};
};

struct GBE_DotaPracticeLobbyKickRequest
{
    bool has_account_id{};
    uint32 account_id{};
};

struct GBE_DotaPracticeLobbyBroadcastChannelRequest
{
    bool has_channel{};
    uint32 channel{};
    bool has_country_code{};
    std::string country_code;
    bool has_description{};
    std::string description;
    bool has_language_code{};
    std::string language_code;
};

struct GBE_DotaJoinChatChannelRequest
{
    bool has_channel_name{};
    std::string channel_name;
    bool has_channel_type{};
    uint32 channel_type{};
};

struct GBE_DotaLeaveChatChannelRequest
{
    bool has_channel_id{};
    uint64 channel_id{};
};

struct GBE_DotaChatMessageRequest
{
    bool has_account_id{};
    uint32 account_id{};
    bool has_channel_id{};
    uint64 channel_id{};
    bool has_persona_name{};
    std::string persona_name;
    bool has_text{};
    std::string text;
};

inline void GBE_GC_DebugLog(const char *scope, const char *fmt, ...)
{
    const char *log_scope = scope ? scope : "GC";
    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, log_scope))
        return;

    va_list args;
    va_start(args, fmt);
    ::gbe::diag::LogV(::gbe::diag::Level::Debug, nullptr, nullptr, log_scope, fmt, args);
    va_end(args);
}

inline uint32 GBE_GC_MaskedEMsg(uint32 msg_type)
{
    return msg_type & (~GBE_kProtoMask);
}


struct GBE_Dota7034RequestShape
{
    uint32 game_state{};
    uint32 send_reason{};
    uint32 first_blood_happened{};
    uint32 radiant_kills{};
    uint32 dire_kills{};
    uint32 radiant_lead{};
    uint32 building_state{};
    uint64 connected_steam_id{};
    uint32 connected_hero_id{};
    uint64 draft_steam_id{};
    uint32 draft_team{};
    uint32 draft_team_slot{};
    uint64 disconnected_steam_id{};
    uint32 disconnected_lobby_state{};
    uint32 disconnected_game_state{};
    bool has_game_state{};
    bool has_send_reason{};
    bool has_first_blood_happened{};
    bool has_radiant_kills{};
    bool has_dire_kills{};
    bool has_radiant_lead{};
    bool has_building_state{};
    bool has_connected_player{};
    bool has_connected_steam_id{};
    bool has_connected_hero_id{};
    bool has_draft{};
    bool has_draft_steam_id{};
    bool has_draft_team{};
    bool has_draft_team_slot{};
    bool has_disconnected_player{};
    bool has_disconnected_steam_id{};
    bool has_disconnected_lobby_state{};
    bool has_disconnected_game_state{};
};

struct GBE_DotaEmptyRequestShape
{
    bool valid{};
    uint32 field_count{};
};

struct GBE_DotaRankRequestShape
{
    bool valid{};
    uint32 field_count{};
    uint32 rank_type{};
    bool has_rank_type{};
};


#endif // GBE_DOTA_GC_TYPES_H
