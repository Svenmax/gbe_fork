#ifndef GBE_DOTA_SO_PROTO_BUILDERS_H
#define GBE_DOTA_SO_PROTO_BUILDERS_H

#include "dll/econ_item.h"
#include "dota2/dota_gc_types.h"
#include <steammessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <dota/dota_gcmessages.pb.h>

class Steam_Game_Coordinator;

// Low-level Dota 2 protobuf wire utilities, donor capture rewriters, ID generators,
// and Shared Object (SO 2004 / 2011 / 2014 / 2015 / 2016 / 24 / 25 / 26) payload builders.

std::string GBE_NormalizeDotaPracticeLobbyConnect(const std::string &connect);
std::string GBE_BuildDotaPracticeLobbyConnectPair(const std::string &endpoint);
std::string GBE_FormatDotaPracticeLobbyLoopbackConnect();
std::string GBE_FormatDotaPracticeLobbyConnectFromEndpoint(const char *endpoint);
std::string GBE_FormatDotaPracticeLobbyConnectFromIp(uint32 ip);
uint32 GBE_ParseDotaPracticeLobbyConnectIPv4(const std::string &connect);
std::string GBE_GetDotaPracticeLobbyFirstConnectEndpoint(const std::string &connect);
uint64 GBE_BuildDotaPracticeLobbyIpServerId(uint32 ip);
bool GBE_ReadVarUint64(const uint8 *data, size_t size, size_t &offset, uint64 &value, size_t *raw_begin = nullptr, size_t *raw_end = nullptr);
GBE_ProtoFieldView GBE_FindProtoField(const uint8 *data, size_t size, uint32 wanted_field);
bool GBE_ReadNextProtoField(
    const uint8 *data,
    size_t size,
    size_t &offset,
    uint32 &field_number,
    uint32 &wire_type,
    size_t &field_offset,
    size_t &value_offset,
    size_t &value_size,
    size_t &field_end);
void GBE_AppendVarUint64(std::string &buffer, uint64 value);
void GBE_AppendLittleEndian32(std::string &buffer, uint32 value);
void GBE_AppendLittleEndian64(std::string &buffer, uint64 value);
void GBE_AppendRawBytes(std::string &buffer, const uint8 *data, size_t size);
void GBE_AppendProtoVarIntField(std::string &buffer, uint32 field_number, uint64 value);
void GBE_AppendProtoFixed64Field(std::string &buffer, uint32 field_number, uint64 value);
void GBE_AppendProtoBytesField(std::string &buffer, uint32 field_number, const std::string &value);
void GBE_AppendProtoFixed32Field(std::string &buffer, uint32 field_number, uint32 value);
bool GBE_RewriteProtoVarIntFields(
    const std::string &input,
    const std::vector<uint32> &field_numbers,
    uint64 value,
    std::string &output,
    bool *rewrote = nullptr);
std::vector<uint8> GBE_VectorFromBytes(const uint8 *data, size_t size);
size_t GBE_CountBytePatternMatches(const std::string &buffer, const std::vector<uint8> &needle);
std::string GBE_FormatHexPrefix(const uint8 *data, size_t size, size_t max_bytes);
std::string GBE_FormatHex(const uint8 *data, size_t size);
void GBE_LogHexDump(const char *tag, const char *label, const std::string &message, size_t bytes_per_line);
bool GBE_FindAndOverwriteBytes(std::string &buffer, const std::vector<uint8> &needle, const std::vector<uint8> &replacement);
bool GBE_DecodeHexString(const char *hex, std::string &decoded);
bool GBE_FindAndOverwriteString(std::string &buffer, const std::string &needle, const std::string &replacement);
bool GBE_EncodeVarUint64WithExpectedSize(uint64 value, size_t expected_size, std::vector<uint8> &encoded);
bool GBE_BuildDotaLobbyAdditionalStartupAccountDataPayload(uint32 account_id, std::string &payload);
bool GBE_AppendDotaLobbyAdditionalStartupAccountMessage(std::string &object_2015, uint32 account_id);
std::string GBE_BuildDotaLobbyTeamDetailsPayload(bool is_home_team);
void GBE_BuildDotaStaticLobbyObject2014(
    const std::string &player_name,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    std::string &object_2014,
    uint64 owner_steam_id = 0ull);
bool GBE_BuildDotaServerLobbyObject2015(size_t member_count, uint32 extra_startup_account_id, std::string &object_2015);
void GBE_AppendDotaLobbyEventPeriodicResource(
    std::string &account_points,
    uint32 periodic_resource_id,
    uint32 remaining,
    uint32 max);
void GBE_AppendDotaLobbyEventAccountPoints(
    std::string &event_points,
    uint32 account_id,
    uint32 normal_points,
    uint32 premium_points,
    bool owned,
    uint32 event_level,
    bool include_periodic_resources);
void GBE_AppendDotaLobbyEventPoints(
    std::string &object_2016,
    uint32 event_id,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    uint32 owner_account_id,
    uint32 normal_points,
    uint32 premium_points,
    bool owner_owned,
    bool non_owner_owned,
    uint32 event_level,
    bool include_periodic_resources);
void GBE_BuildDotaServerStaticLobbyObject2016(uint32 account_id, uint64 steam_id, uint32 game_mode, std::string &object_2016);
void GBE_BuildDotaServerStaticLobbyObject2016(
    uint32 account_id,
    uint64 steam_id,
    uint32 game_mode,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    std::string &object_2016);
void GBE_BuildDotaLobbyMemberObject2004(const GBE_DotaLobbyMemberState &member, uint32 lobby_state, uint32 lobby_game_state, std::string &member_state);
std::vector<GBE_DotaLobbyMemberState> GBE_BuildDotaLobbyMembers(
    uint64 owner_steam_id,
    uint32 owner_account_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool owner_connected,
    const std::vector<GBE_DotaLobbyMemberState> &members);
bool GBE_DotaLobbyMembersEqual(
    const std::vector<GBE_DotaLobbyMemberState> &left,
    const std::vector<GBE_DotaLobbyMemberState> &right);
bool GBE_DotaLobbyMembersContainSteamId(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id);
bool GBE_FindDotaLobbyMemberIndex(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id, size_t &index);
void GBE_PreserveDotaLobbyOwnerTransferSlots(
    std::vector<GBE_DotaLobbyMemberState> &members,
    const std::vector<GBE_DotaLobbyMemberState> &previous_members,
    uint64 previous_owner_steam_id,
    uint64 new_owner_steam_id);
void GBE_UpsertDotaLobbyMember(std::vector<GBE_DotaLobbyMemberState> &members, const GBE_DotaLobbyMemberState &member);
bool GBE_IsDotaPracticeLobbyPrelaunchState(uint64 server_id, uint64 match_id, uint32 game_start_time, const std::string &connect);
bool GBE_RewriteProtoVarintBytesRecursive(
    const std::string &input,
    const std::vector<uint8> &old_encoded,
    uint32 target_field_number,
    uint64 new_value,
    std::string &output,
    size_t &replacement_count);
bool GBE_RewriteAccountIdVarintInDirectProtoBody(
    std::string &message,
    uint32 account_id,
    size_t &replacement_count);
bool GBE_TryPatchDotaAccountIdVarint(
    std::string &message,
    uint32 account_id,
    const char *log_scope,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note);
bool GBE_TryPatchDotaAccountIdFixed32(std::string &message, uint32 account_id, const char *log_scope);
bool GBE_RewriteDotaAccountBoundObjectData(const std::string &input, int type_id, uint32 account_id, std::string &output);
bool GBE_PatchDotaWelcomeAccountObjects(std::string &inner_body, uint32 account_id);
bool GBE_ExtractProtoFieldUint64(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, uint64 &value);
bool GBE_ExtractProtoFieldUint32(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, uint32 &value);
std::string GBE_FormatIPv4(uint32 value);
bool GBE_IsPoisonDotaConnectIPv4(uint32 host_order_ip) noexcept;
bool GBE_ExtractProtoFieldBytes(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::string &value);
bool GBE_ExtractProtoPackedUint32Field(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::vector<uint32> &values);
std::string GBE_FormatDota7034LeaverStateSummary(const std::string &input);
std::string GBE_FormatDota7034PlayerSummary(const std::string &input);
std::string GBE_FormatDota7034DraftSummary(const std::string &input);
std::string GBE_FormatDotaLobbyMemberStateSummary(const std::string &input);
std::string GBE_FormatDotaStaticLobbyMemberSummary(const std::string &input);
std::string GBE_FormatDotaServerStaticLobbyMemberSummary(const std::string &input);
std::string GBE_FormatProtoRepeatedVarIntFieldSummary(const std::string &input, uint32 target_field);
std::string GBE_FormatDotaLobbyAuxFieldSummary(const std::string &input);
uint32 GBE_CountProtoRepeatedBytesField(const std::string &input, uint32 target_field);
std::string GBE_FormatProtoTopLevelFieldSummary(const uint8 *data, size_t size);
std::string GBE_FormatProtoFieldLayoutSummary(const std::string &input);
std::string GBE_FormatDota7034Summary(const uint8 *data, size_t size);
GBE_Dota7034RequestShape GBE_ParseDota7034RequestShape(const uint8 *data, size_t size);
std::string GBE_BuildDota7034LeaverStatePayload(uint32 lobby_state, uint32 game_state);
GBE_DotaEmptyRequestShape GBE_ParseDotaEmptyRequestShape(const uint8 *data, size_t size);
GBE_DotaRankRequestShape GBE_ParseDotaRankRequestShape(const uint8 *data, size_t size);
bool GBE_IsDotaRankTypeSupported(uint32 rank_type);
bool GBE_IsDotaDireTeam(uint32 team);
bool GBE_RewriteDotaLobbyTemplateMemberObject(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool force_connected_leaver_state,
    std::string &output);
bool GBE_RewriteDotaServerStaticLobbyMemberObject(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    std::string &output);
void GBE_PopulateDotaPracticeLobbyDetailsFromProto(
    const gamecoordinator::dota::CMsgPracticeLobbySetDetails &proto,
    GBE_DotaPracticeLobbyDetailsRequest &request);
bool GBE_ParseDotaPracticeLobbySetDetailsBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyDetailsRequest &request);
bool GBE_ParseDotaPracticeLobbySetTeamSlotBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbySetTeamSlotRequest &request);
bool GBE_ParseDotaPracticeLobbyKickBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyKickRequest &request);
bool GBE_ParseDotaPracticeLobbyCreateBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyCreateRequest &request);
bool GBE_ParseDotaPracticeLobbyJoinBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyJoinRequest &request);
bool GBE_ParseDotaInviteToLobbyBody(const uint8 *body, size_t body_size, GBE_DotaInviteToLobbyRequest &request);
bool GBE_ParseDotaLobbyInviteResponseBody(const uint8 *body, size_t body_size, GBE_DotaLobbyInviteResponseRequest &request);
bool GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request);
bool GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request);
bool GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request);
bool GBE_ParseDotaJoinChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaJoinChatChannelRequest &request);
bool GBE_ParseDotaLeaveChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaLeaveChatChannelRequest &request);
bool GBE_ParseDotaChatMessageBody(const uint8 *body, size_t body_size, GBE_DotaChatMessageRequest &request);
bool GBE_ParseDirectProtoContext(const void *pubData, uint32 cubData, ProtoBufMsgHeader_t &hdr, CMsgProtoBufHeader &protohdr, const uint8 *&body, size_t &body_size);
bool GBE_ShouldTraceGCProtoBoundary(uint32 emsg);
void GBE_LogGCProtoBoundary(const char *scope, const char *direction, void *self, bool is_server, uint32 emsg, const void *data, uint32 size);
bool GBE_PatchDotaTemplateIdentifiers(
    std::string &message,
    uint32 account_id,
    uint64 steam_id,
    bool replace_account,
    bool replace_steam_id,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note);
bool GBE_PatchDotaLobbyTemplateIdentifiers(std::string &message, uint32 account_id, uint64 steam_id, uint64 lobby_id);
bool GBE_PatchDotaLobbyTemplateIdentifiersIfPresent(std::string &message, uint64 steam_id, uint64 lobby_id);
bool GBE_ForceDotaLobbyCacheOwnerSOID(std::string &message, uint64 lobby_id);
bool GBE_ForceDotaLobbyUpdateOwnerSOID(std::string &message, uint64 lobby_id);
void GBE_LogDotaSOMultipleObjectsSummary(const char *tag, const char *label, const std::string &message);
void GBE_LogDotaSOCacheSubscribedSummary(const char *tag, const char *label, const std::string &message);
bool GBE_RewriteDotaLobbyTemplateObject2004(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    bool rewrite_runtime_fields,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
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
    std::string &output);
bool GBE_RewriteDotaLobbyTemplateObject2015(
    const std::string &input,
    bool clear_existing_startup_data,
    uint32 extra_startup_account_id,
    std::string &output);
bool GBE_RewriteDotaLobbyTemplateObject2014(const std::string &input, const std::string &player_name, std::string &output);
bool GBE_RewriteDotaLobbyTemplateObject2016(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool force_connected_leaver_state,
    std::string &output);
uint32 GBE_GetDotaPracticeLobbyStartupAccountIdForState(uint32 account_id, uint32 lobby_state, uint32 lobby_game_state);
bool GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
    std::string &message,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    bool rewrite_runtime_fields,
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
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    const std::string &pass_key);
uint64 GBE_GenerateDotaLobbyId();
uint64 GBE_ParseUint64OrZero(const char *text);
uint32 GBE_ParseUint32OrZero(const char *text);
uint64 GBE_GenerateDotaChatChannelId();
uint64 GBE_GenerateDotaPostGameChatChannelId();
uint64 GBE_GenerateDotaMatchId();
uint64 GBE_GenerateDotaSOChangeVersion(uint64 lobby_id, uint64 owner_id);
uint64 GBE_GenerateDotaLobbyInviteGid(uint64 lobby_id, uint64 invitee_steam_id, uint64 &cache_version);
bool GBE_ExtractWrappedClientFromGCPayload(
    const std::string &wrapped_message,
    uint32 expected_inner_emsg,
    std::string &inner_payload);
bool GBE_PatchDotaPracticeLobbyLaunchTemplate(
    std::string &message,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    bool patch_server_id,
    bool patch_game_start_time,
    bool patch_connect,
    const char *stage_note);
bool GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
    const char *wrapped_template_hex,
    const char *stage_note,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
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
    uint32 lobby_state,
    uint32 lobby_game_state,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyLaunchPeripheralMessage(
    const char *template_hex,
    uint64 steam_id,
    uint64 lobby_id,
    uint64 server_id,
    bool patch_server_id,
    std::string &message);
bool GBE_BuildDotaPersonaStatePeripheralMessage(
    const char *template_hex,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message);
bool GBE_ExtractWrappedDotaDirectContext(const void *pubData, uint32 cubData, GBE_DotaWrappedDirectContext &context);
bool GBE_BuildWrappedDotaReplayMessage(const std::string &inner_payload, const std::string &outer_session_field_raw, uint64 steam_id, std::string &message);
bool GBE_BuildDotaPracticeLobbyResponsePayload(uint64 request_job_id, std::string &message);
bool GBE_BuildDotaZeroHeaderPayload(uint32 emsg, const std::string &body, std::string &message);
bool GBE_BuildDotaJobReplyPayload(uint32 emsg, uint64 request_job_id, const std::string &body, std::string &message);
bool GBE_BuildDotaJobReplyOrZeroHeaderPayload(uint32 emsg, bool has_request_job, uint64 request_job_id, const std::string &body, std::string &message);
std::string GBE_BuildDotaPracticeLobbyListEntryBody(
    uint64 lobby_id,
    uint32 account_id,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool requires_pass_key,
    uint32 player_count,
    uint32 max_player_count,
    const std::string &lan_host_ping_location);
bool GBE_BuildDotaLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message);
bool GBE_BuildDotaLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message);
bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message);
bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message);
bool GBE_BuildDotaPracticeLobbyJoinResponsePayload(bool has_request_job, uint64 request_job_id, uint32 result, std::string &message);
bool GBE_BuildDotaInvitationCreatedPayload(uint64 group_id, uint64 steam_id, bool user_offline, std::string &message);
bool GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
    uint64 lobby_id,
    uint64 inviter_steam_id,
    uint64 invitee_steam_id,
    const std::string &inviter_name,
    const std::vector<std::pair<uint64, std::string>> &members,
    std::string &message);
bool GBE_IsDotaLobbyInviteCacheSubscribedPayload(const std::string &message);
bool GBE_BuildDotaOtherJoinedChannelPayload(uint64 channel_id, const std::string &persona_name, uint64 steam_id, std::string &message);
bool GBE_BuildDota8728ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota8887ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7428ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota8794ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota4524ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDotaGameMatchSignOutResponsePayload(uint64 match_id, uint32 duration, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDotaSubmitPlayerReportResponseV2Payload(const uint8 *request_body, size_t request_body_size, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7388MinimalResponsePayload(uint32 event_id, uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7535ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota2582LookupAccountNameResponsePayload(uint32 account_id, const std::string &account_name, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7504ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota8096ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota8801ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota8880ResponsePayload(const GBE_DotaRankRequestShape &request_shape, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7451BatchPlayerResourcesResponsePayload(const std::vector<uint32> &account_ids, bool has_request_job, uint64 request_job_id, std::string &message);
bool GBE_BuildDota7034ConnectedPlayersResponsePayload(
    uint64 steam_id,
    uint32 lobby_state,
    uint32 game_state,
    uint32 owner_team,
    uint32 owner_slot,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    const GBE_Dota7034RequestShape &request_shape,
    bool has_request_job,
    uint64 request_job_id,
    std::string &message);
bool GBE_BuildDotaJoinChatChannelResponsePayload(
    uint64 steam_id,
    uint64 generic_lobby_id,
    uint64 channel_id,
    const std::string &channel_name,
    const std::string &player_name,
    const std::vector<GBE_DotaLobbyMemberState> &channel_members,
    uint64 owner_steam_id,
    const std::string &owner_name,
    uint32 channel_type,
    std::string &message);
bool GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
    uint64 steam_id,
    uint64 channel_id,
    const std::string &channel_name,
    const std::string &player_name,
    std::string &message);
bool GBE_BuildDotaOtherLeftChannelPayload(uint64 channel_id, uint64 steam_id, std::string &message);
bool GBE_BuildDotaChatMessagePayload(
    const std::string &request_body,
    const GBE_DotaChatMessageRequest &request,
    uint64 channel_id,
    uint32 account_id,
    const std::string &persona_name,
    std::string &message);
bool GBE_IsDotaOtherLeftChannelPayloadForChannel(const std::string &message, uint64 channel_id);
bool GBE_BuildDotaLobbyCacheUnsubscribedPayload(uint64 lobby_id, std::string &message);
bool GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(uint32 owner_type, uint64 owner_id, std::string &message);
bool GBE_PushDotaPlayerEquippedItemsCacheToGC(
    Steam_Game_Coordinator *target_gc,
    const CSteamID &player_steam_id,
    const std::vector<Econ_Item> &source_items,
    bool unsubscribe_first,
    const char *reason);
bool GBE_PushDotaHeroEquippedItemUpdatesToClientGC(
    Steam_Game_Coordinator *client_gc,
    const CSteamID &player_steam_id,
    uint32 hero_id,
    const std::vector<Econ_Item> &source_items,
    const char *reason);
bool GBE_BuildDotaRemoveLobbyInvitePayload(uint64 lobby_id, uint64 owner_steam_id, std::string &message);
bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(uint64 lobby_id, std::string &message);
bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
    uint64 lobby_id,
    bool has_version,
    uint64 version,
    bool has_service_id,
    uint32 service_id,
    const std::vector<uint32> &service_list,
    bool has_sync_version,
    uint64 sync_version,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyKickedPopupPayload(std::string &message);
bool GBE_BuildDotaDestroyLobbyResponsePayload(uint64 request_job_id, std::string &message);
void GBE_BuildDotaPracticeLobbySOObjectData(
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
    std::string &object_2015,
    std::string &object_2016,
    std::string &object_2004,
    std::string &object_2014);
bool GBE_BuildDotaPracticeLobbyCacheSubscribedPayload(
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
    std::string &message);
bool GBE_BuildDotaPracticeLobbyDetailsUpdatePurePayload(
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
    bool include_server_lobby_placeholder,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
    const char *wrapped_template_hex,
    const char *template_note,
    bool require_lobby_identifiers,
    bool rewrite_runtime_fields,
    bool force_lobby_owner_soid,
    bool rewrite_2015,
    uint32 account_id,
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
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedPreludeTemplateReplay(
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedLargePreludeTemplateReplay(
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(
    uint32 account_id,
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
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message);
bool GBE_BuildDotaPracticeLobbyDetailsUpdatePayload(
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
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    std::string &message);
bool GBE_BuildDotaDirectReplayMessage(
    const uint8 *template_bytes,
    size_t template_size,
    uint32 account_id,
    uint64 steam_id,
    bool replace_account,
    bool replace_steam_id,
    bool has_target_job,
    uint64 target_job,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note,
    std::string &message);
bool GBE_ExtractDotaHelloContext(const void *pubData, uint32 cubData, GBE_DotaHelloContext &context);
bool GBE_ExtractDirectDotaHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaHelloContext &context);
bool GBE_ExtractDirectDotaServerHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaServerHelloContext &context);
bool GBE_BuildDotaWelcomeBody(uint64 steam_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &inner_body);
bool GBE_BuildDirectDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message);
bool GBE_BuildDirectDotaServerWelcome(uint64 steam_id, uint32 app_id, const GBE_DotaServerHelloContext &context, std::string &message);
bool GBE_BuildDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message);

#endif // GBE_DOTA_SO_PROTO_BUILDERS_H
