/* Dota 2 Practice Lobby SO (2004/2011/2014/2015/2016/24/25/26/29), Invite & Chat Builders */

#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>
#include <unordered_set>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>

using namespace gamecoordinator::tf2;
bool GBE_BuildDotaLobbyAdditionalStartupAccountDataPayload(uint32 account_id, std::string &payload)
{
    payload.clear();
    if (account_id == 0)
        return true;

    GBE_AppendProtoVarIntField(payload, 1u, account_id);

    // CMsgLobbyPlayerPlusSubscriptionData (field 2) - mark as Plus subscriber
    // Contains repeated HeroBadge entries; empty is valid (no hero badges yet).
    std::string plus_data;
    GBE_AppendProtoBytesField(payload, 2u, plus_data);

    return true;
}
bool GBE_AppendDotaLobbyAdditionalStartupAccountMessage(std::string &object_2015, uint32 account_id)
{
    if (account_id == 0)
        return true;

    std::string startup_payload;
    if (!GBE_BuildDotaLobbyAdditionalStartupAccountDataPayload(account_id, startup_payload))
        return false;

    std::string startup_message;
    GBE_AppendProtoVarIntField(startup_message, 1u, GBE_kDotaLobbyAdditionalAccountData);
    GBE_AppendProtoBytesField(startup_message, 2u, startup_payload);
    GBE_AppendProtoBytesField(object_2015, 2u, startup_message);
    return true;
}
std::string GBE_BuildDotaLobbyTeamDetailsPayload(bool is_home_team)
{
    std::string team_details;
    // Keep scratch-built 2004.field17 structurally non-empty so prelaunch
    // updates do not collapse official team-details/completion state.
    GBE_AppendProtoVarIntField(team_details, 8u, 0u);
    GBE_AppendProtoVarIntField(team_details, 17u, is_home_team ? 1u : 0u);
    return team_details;
}
void GBE_BuildDotaStaticLobbyObject2014(
    const std::string &player_name,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    std::string &object_2014,
    uint64 owner_steam_id)
{
    object_2014.clear();

    if (members.empty()) {
        std::string name_entry;
        GBE_AppendProtoBytesField(name_entry, 1u, player_name);
        GBE_AppendProtoVarIntField(name_entry, 2u, 0u);
        GBE_AppendProtoBytesField(object_2014, 1u, name_entry);
        return;
    }

    Steam_Client *steam_client = get_steam_client();
    for (size_t i = 0; i < members.size(); ++i) {
        const GBE_DotaLobbyMemberState &member = members[i];
        std::string live_persona;
        if (member.steam_id != 0ull && steam_client && steam_client->steam_friends) {
            const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(CSteamID((uint64)member.steam_id));
            if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                live_persona = friend_name;
        }

        const uint64 effective_owner_steam_id =
            owner_steam_id != 0ull ? owner_steam_id : (i == 0 ? member.steam_id : 0ull);
        const std::string entry_name = gbe::dota::ResolveStaticLobbyMemberName(
            member, effective_owner_steam_id, player_name, live_persona);

        std::string name_entry;
        GBE_AppendProtoBytesField(name_entry, 1u, entry_name);
        GBE_AppendProtoVarIntField(name_entry, 2u, 0u);
        GBE_AppendProtoBytesField(object_2014, 1u, name_entry);
    }
}
bool GBE_BuildDotaServerLobbyObject2015(size_t member_count, uint32 extra_startup_account_id, std::string &object_2015)
{
    object_2015.clear();

    // CSODOTAServerLobbyMember is empty, but official SO payloads keep this
    // repeated field aligned with the visible lobby member count.
    const size_t effective_member_count = std::max<size_t>(member_count, 1u);
    for (size_t i = 0; i < effective_member_count; ++i)
        GBE_AppendProtoBytesField(object_2015, 1u, std::string());
    return GBE_AppendDotaLobbyAdditionalStartupAccountMessage(object_2015, extra_startup_account_id);
}
void GBE_AppendDotaLobbyEventPeriodicResource(
    std::string &account_points,
    uint32 periodic_resource_id,
    uint32 remaining,
    uint32 max)
{
    std::string resource;
    GBE_AppendProtoVarIntField(resource, 1u, periodic_resource_id);
    GBE_AppendProtoVarIntField(resource, 2u, remaining);
    GBE_AppendProtoVarIntField(resource, 3u, max);
    GBE_AppendProtoBytesField(account_points, 31u, resource);
}
void GBE_AppendDotaLobbyEventAccountPoints(
    std::string &event_points,
    uint32 account_id,
    uint32 normal_points,
    uint32 premium_points,
    bool owned,
    uint32 event_level,
    bool include_periodic_resources)
{
    std::string account_points;
    GBE_AppendProtoVarIntField(account_points, 1u, account_id);
    GBE_AppendProtoVarIntField(account_points, 2u, normal_points);
    GBE_AppendProtoVarIntField(account_points, 3u, premium_points);
    GBE_AppendProtoVarIntField(account_points, 4u, owned ? 1u : 0u);
    GBE_AppendProtoVarIntField(account_points, 7u, event_level);
    GBE_AppendProtoVarIntField(account_points, 12u, 0u);
    GBE_AppendProtoVarIntField(account_points, 26u, 0u);
    GBE_AppendProtoVarIntField(account_points, 27u, 0u);
    GBE_AppendProtoVarIntField(account_points, 28u, 0u);
    if (include_periodic_resources) {
        GBE_AppendDotaLobbyEventPeriodicResource(account_points, 15u, 10u, 10u);
        GBE_AppendDotaLobbyEventPeriodicResource(account_points, 28u, 1000u, 1000u);
    }

    GBE_AppendProtoBytesField(event_points, 2u, account_points);
}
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
    bool include_periodic_resources)
{
    std::string event_points;
    GBE_AppendProtoVarIntField(event_points, 1u, event_id);
    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == 0ull)
            continue;
        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
        if (member_account_id == 0u)
            continue;
        GBE_AppendDotaLobbyEventAccountPoints(
            event_points,
            member_account_id,
            normal_points,
            premium_points,
            member_account_id == owner_account_id ? owner_owned : non_owner_owned,
            event_level,
            include_periodic_resources);
    }
    GBE_AppendProtoBytesField(object_2016, 3u, event_points);
}
void GBE_BuildDotaServerStaticLobbyObject2016(uint32 account_id, uint64 steam_id, uint32 game_mode, std::string &object_2016)
{
    std::vector<GBE_DotaLobbyMemberState> members;
    GBE_DotaLobbyMemberState owner{};
    owner.steam_id = steam_id;
    owner.account_id = account_id;
    members.push_back(owner);
    GBE_BuildDotaServerStaticLobbyObject2016(account_id, steam_id, game_mode, members, object_2016);
}
void GBE_BuildDotaServerStaticLobbyObject2016(
    uint32 account_id,
    uint64 steam_id,
    uint32 game_mode,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    std::string &object_2016)
{
    object_2016.clear();

    std::vector<GBE_DotaLobbyMemberState> effective_members = members;
    if (effective_members.empty()) {
        GBE_DotaLobbyMemberState owner{};
        owner.steam_id = steam_id;
        owner.account_id = account_id;
        effective_members.push_back(owner);
    }

    bool wrote_owner_event_points = false;
    bool include_event_points = false;
    for (const GBE_DotaLobbyMemberState &member : effective_members) {
        const uint64 member_steam_id = member.steam_id;
        if (member_steam_id == 0ull) {
            GBE_AppendProtoBytesField(object_2016, 1u, std::string(1u, '\0'));
            continue;
        }

        if (member.connected)
            include_event_points = true;

        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member_steam_id).GetAccountID();

        std::string member_bytes;
        GBE_AppendProtoFixed64Field(member_bytes, 1u, member_steam_id);
        GBE_AppendProtoVarIntField(member_bytes, 9u, 0u);
        GBE_AppendProtoVarIntField(member_bytes, 11u, 1u); // is_plus_subscriber = true
        GBE_AppendProtoFixed64Field(member_bytes, 12u, 0ull);
        GBE_AppendProtoVarIntField(member_bytes, 13u, 0u);
        if (game_mode != 2u && member.connected)
            GBE_AppendProtoFixed32Field(member_bytes, 16u, 0u);
        for (size_t i = 0; i < 4; ++i)
            GBE_AppendProtoVarIntField(member_bytes, 19u, 0u);
        GBE_AppendProtoBytesField(object_2016, 1u, member_bytes);

        if (!wrote_owner_event_points && member_account_id == account_id)
            wrote_owner_event_points = true;
    }

    if (account_id != 0u)
        wrote_owner_event_points = true;

    GBE_AppendProtoFixed32Field(object_2016, 2u, 0u);

    if (include_event_points && account_id != 0u && wrote_owner_event_points) {
        // Declare ownership for all known Dota 2 event/Battle Pass IDs so that
        // world items (creep skins, tower skins, weather, etc.) bound to any
        // historical event are not marked "Unavailable" by the client.
        // Known event IDs span from ~7 (TI4) through ~56 (TI 2024+).
        // We iterate a wide range and mark all as owned with a reasonable level.
        for (uint32 eid = 7; eid <= 60; eid++) {
            bool include_periodic = (eid == 19u); // only TI7 gets periodic resources
            GBE_AppendDotaLobbyEventPoints(object_2016, eid, effective_members, account_id, 1000u, 0u, true, true, 1u, include_periodic);
        }
    }
}
void GBE_BuildDotaLobbyMemberObject2004(const GBE_DotaLobbyMemberState &member, uint32 lobby_state, uint32 lobby_game_state, std::string &member_state)
{
    member_state.clear();
    if (member.steam_id == 0ull) {
        member_state.assign(1u, '\0');
        return;
    }

    GBE_AppendProtoFixed64Field(member_state, 1u, member.steam_id);
    if (member.hero_id != 0u)
        GBE_AppendProtoVarIntField(member_state, 2u, member.hero_id);
    GBE_AppendProtoVarIntField(member_state, 3u, member.team);
    if (member.slot != 0u)
        GBE_AppendProtoVarIntField(member_state, 7u, member.slot);

    // Leaver status (field 16):
    // Pre-game (lobby UI/setup): Real GC always writes field 16 = 1 for all members,
    //   which Dota uses to determine member presence/color in the lobby chat panel.
    // In-game (state=RUN, game_state>=1): field 16 is only written for disconnected
    //   members (value=1=DISCONNECTED); connected members omit it entirely.
    uint32 effective_leaver = member.leaver_status;
    if (effective_leaver == 0u && !member.connected && lobby_state == 2u && lobby_game_state >= 1u)
        effective_leaver = 1u; // DOTA_LEAVER_DISCONNECTED
    if (effective_leaver != 0u) {
        GBE_AppendProtoVarIntField(member_state, 16u, effective_leaver);
        if (lobby_state == 2u && lobby_game_state >= 1u)
            GBE_AppendProtoVarIntField(member_state, 28u, 0u);
    } else if (lobby_state != 2u || lobby_game_state < 1u) {
        // Pre-game: write field 16 = 1 to match real GC behavior
        GBE_AppendProtoVarIntField(member_state, 16u, 1u);
    }
}
std::vector<GBE_DotaLobbyMemberState> GBE_BuildDotaLobbyMembers(
    uint64 owner_steam_id,
    uint32 owner_account_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool owner_connected,
    const std::vector<GBE_DotaLobbyMemberState> &members)
{
    std::vector<GBE_DotaLobbyMemberState> result;

    auto append_or_update = [&result](GBE_DotaLobbyMemberState member) {
        if (member.steam_id == 0ull) {
            result.push_back(member);
            return;
        }
        if (member.account_id == 0u)
            member.account_id = CSteamID((uint64)member.steam_id).GetAccountID();
        for (GBE_DotaLobbyMemberState &existing : result) {
            if (existing.steam_id == member.steam_id) {
                if (member.name.empty() && !existing.name.empty())
                    member.name = existing.name;
                existing = member;
                return;
            }
        }
        result.push_back(member);
    };

    bool has_owner = false;
    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == owner_steam_id) {
            has_owner = true;
            break;
        }
    }

    if (!has_owner) {
        GBE_DotaLobbyMemberState owner{};
        owner.steam_id = owner_steam_id;
        owner.account_id = owner_account_id;
        owner.team = owner_team;
        owner.slot = owner_slot;
        owner.hero_id = owner_hero_id;
        owner.connected = owner_connected;
        append_or_update(owner);
    }

    for (GBE_DotaLobbyMemberState member : members) {
        if (member.steam_id == owner_steam_id) {
            member.account_id = owner_account_id;
            member.team = owner_team;
            member.slot = owner_slot;
            member.hero_id = owner_hero_id;
            member.connected = owner_connected;
        } else if (member.team == GBE_kDotaTeamPlayerPool) {
            member.slot = 0u;
        }
        append_or_update(member);
    }

    return result;
}
bool GBE_DotaLobbyMembersEqual(
    const std::vector<GBE_DotaLobbyMemberState> &left,
    const std::vector<GBE_DotaLobbyMemberState> &right)
{
    if (left.size() != right.size())
        return false;

    for (size_t i = 0; i < left.size(); ++i) {
        if (left[i].steam_id != right[i].steam_id ||
                left[i].account_id != right[i].account_id ||
                left[i].team != right[i].team ||
                left[i].slot != right[i].slot ||
                left[i].hero_id != right[i].hero_id ||
                left[i].connected != right[i].connected ||
                left[i].name != right[i].name)
            return false;
    }

    return true;
}
bool GBE_DotaLobbyMembersContainSteamId(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id)
{
    if (steam_id == 0ull)
        return false;

    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == steam_id)
            return true;
    }

    return false;
}
bool GBE_FindDotaLobbyMemberIndex(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id, size_t &index)
{
    if (steam_id == 0ull)
        return false;

    for (size_t i = 0; i < members.size(); ++i) {
        if (members[i].steam_id == steam_id) {
            index = i;
            return true;
        }
    }

    return false;
}
void GBE_PreserveDotaLobbyOwnerTransferSlots(
    std::vector<GBE_DotaLobbyMemberState> &members,
    const std::vector<GBE_DotaLobbyMemberState> &previous_members,
    uint64 previous_owner_steam_id,
    uint64 new_owner_steam_id)
{
    if (previous_owner_steam_id == 0ull || new_owner_steam_id == 0ull || previous_owner_steam_id == new_owner_steam_id)
        return;

    size_t previous_owner_index = 0;
    size_t previous_new_owner_index = 0;
    if (!GBE_FindDotaLobbyMemberIndex(previous_members, previous_owner_steam_id, previous_owner_index) ||
            !GBE_FindDotaLobbyMemberIndex(previous_members, new_owner_steam_id, previous_new_owner_index))
        return;

    size_t current_new_owner_index = 0;
    if (!GBE_FindDotaLobbyMemberIndex(members, new_owner_steam_id, current_new_owner_index))
        return;

    const GBE_DotaLobbyMemberState new_owner = members[current_new_owner_index];
    std::vector<GBE_DotaLobbyMemberState> reordered(std::max(previous_members.size(), previous_new_owner_index + 1));
    std::vector<bool> occupied(reordered.size(), false);

    if (previous_owner_index < reordered.size()) {
        reordered[previous_owner_index] = GBE_DotaLobbyMemberState{};
        occupied[previous_owner_index] = true;
    }

    reordered[previous_new_owner_index] = new_owner;
    occupied[previous_new_owner_index] = true;

    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == 0ull || member.steam_id == new_owner_steam_id || member.steam_id == previous_owner_steam_id)
            continue;

        size_t previous_index = 0;
        if (GBE_FindDotaLobbyMemberIndex(previous_members, member.steam_id, previous_index)) {
            if (previous_index >= reordered.size()) {
                reordered.resize(previous_index + 1);
                occupied.resize(previous_index + 1, false);
            }
            if (!occupied[previous_index]) {
                reordered[previous_index] = member;
                occupied[previous_index] = true;
                continue;
            }
        }

        reordered.push_back(member);
        occupied.push_back(true);
    }

    while (!reordered.empty() && reordered.back().steam_id == 0ull)
        reordered.pop_back();

    members = reordered;
}
void GBE_UpsertDotaLobbyMember(std::vector<GBE_DotaLobbyMemberState> &members, const GBE_DotaLobbyMemberState &member)
{
    if (member.steam_id == 0ull)
        return;

    for (GBE_DotaLobbyMemberState &existing : members) {
        if (existing.steam_id == member.steam_id) {
            GBE_DotaLobbyMemberState merged = member;
            if (merged.name.empty() && !existing.name.empty())
                merged.name = existing.name;
            existing = std::move(merged);
            return;
        }
    }

    members.push_back(member);
}
bool GBE_IsDotaPracticeLobbyPrelaunchState(uint64 server_id, uint64 match_id, uint32 game_start_time, const std::string &connect)
{
    return server_id == 0ull && match_id == 0ull && game_start_time == 0u && connect.empty();
}
GBE_Dota7034RequestShape GBE_ParseDota7034RequestShape(const uint8 *data, size_t size)
{
    GBE_Dota7034RequestShape shape{};
    if (!data || size == 0)
        return shape;

    GBE_ProtoFieldView view = GBE_FindProtoField(data, size, 2u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.game_state))
        shape.has_game_state = true;

    view = GBE_FindProtoField(data, size, 8u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.send_reason))
        shape.has_send_reason = true;

    view = GBE_FindProtoField(data, size, 6u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.first_blood_happened))
        shape.has_first_blood_happened = true;

    view = GBE_FindProtoField(data, size, 11u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.radiant_kills))
        shape.has_radiant_kills = true;

    view = GBE_FindProtoField(data, size, 12u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.dire_kills))
        shape.has_dire_kills = true;

    view = GBE_FindProtoField(data, size, 14u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.radiant_lead))
        shape.has_radiant_lead = true;

    view = GBE_FindProtoField(data, size, 15u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.building_state))
        shape.has_building_state = true;

    std::string connected_player_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 1u), connected_player_raw) && !connected_player_raw.empty()) {
        shape.has_connected_player = true;

        const uint8 *player_data = reinterpret_cast<const uint8 *>(connected_player_raw.data());
        const size_t player_size = connected_player_raw.size();
        uint64 connected_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(player_data, player_size, GBE_FindProtoField(player_data, player_size, 1u), connected_steam_id)) {
            shape.connected_steam_id = connected_steam_id;
            shape.has_connected_steam_id = true;
        }

        uint32 connected_hero_id = 0;
        if (GBE_ExtractProtoFieldUint32(player_data, player_size, GBE_FindProtoField(player_data, player_size, 2u), connected_hero_id)) {
            shape.connected_hero_id = connected_hero_id;
            shape.has_connected_hero_id = true;
        }
    }

    std::string disconnected_player_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 7u), disconnected_player_raw) && !disconnected_player_raw.empty()) {
        shape.has_disconnected_player = true;

        const uint8 *player_data = reinterpret_cast<const uint8 *>(disconnected_player_raw.data());
        const size_t player_size = disconnected_player_raw.size();
        uint64 disconnected_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(player_data, player_size, GBE_FindProtoField(player_data, player_size, 1u), disconnected_steam_id)) {
            shape.disconnected_steam_id = disconnected_steam_id;
            shape.has_disconnected_steam_id = true;
        }

        std::string leaver_state_raw;
        if (GBE_ExtractProtoFieldBytes(player_data, player_size, GBE_FindProtoField(player_data, player_size, 3u), leaver_state_raw) && !leaver_state_raw.empty()) {
            const uint8 *leaver_state_data = reinterpret_cast<const uint8 *>(leaver_state_raw.data());
            const size_t leaver_state_size = leaver_state_raw.size();
            if (GBE_ExtractProtoFieldUint32(leaver_state_data, leaver_state_size, GBE_FindProtoField(leaver_state_data, leaver_state_size, 1u), shape.disconnected_lobby_state))
                shape.has_disconnected_lobby_state = true;
            if (GBE_ExtractProtoFieldUint32(leaver_state_data, leaver_state_size, GBE_FindProtoField(leaver_state_data, leaver_state_size, 2u), shape.disconnected_game_state))
                shape.has_disconnected_game_state = true;
        }
    }

    std::string draft_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 16u), draft_raw) && !draft_raw.empty()) {
        shape.has_draft = true;

        const uint8 *draft_data = reinterpret_cast<const uint8 *>(draft_raw.data());
        const size_t draft_size = draft_raw.size();
        uint64 draft_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 1u), draft_steam_id)) {
            shape.draft_steam_id = draft_steam_id;
            shape.has_draft_steam_id = true;
        }

        uint32 draft_team = 0;
        if (GBE_ExtractProtoFieldUint32(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 2u), draft_team)) {
            shape.draft_team = draft_team;
            shape.has_draft_team = true;
        }

        uint32 draft_team_slot = 0;
        if (GBE_ExtractProtoFieldUint32(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 3u), draft_team_slot)) {
            shape.draft_team_slot = draft_team_slot;
            shape.has_draft_team_slot = true;
        }
    }

    return shape;
}
std::string GBE_BuildDota7034LeaverStatePayload(uint32 lobby_state, uint32 game_state)
{
    std::string leaver_state;
    GBE_AppendProtoVarIntField(leaver_state, 1u, lobby_state);
    GBE_AppendProtoVarIntField(leaver_state, 2u, game_state);
    GBE_AppendProtoVarIntField(leaver_state, 3u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 4u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 5u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 6u, 0u);
    return leaver_state;
}
bool GBE_IsDotaDireTeam(uint32 team)
{
    return team == GBE_kDotaTeamBadGuys || team == 3u;
}
void GBE_PopulateDotaPracticeLobbyDetailsFromProto(
    const gamecoordinator::dota::CMsgPracticeLobbySetDetails &proto,
    GBE_DotaPracticeLobbyDetailsRequest &request)
{
    request = {};
    if (proto.has_lobby_id()) {
        request.has_lobby_id = true;
        request.lobby_id = proto.lobby_id();
    }
    if (proto.has_game_name()) {
        request.has_room_name = true;
        request.room_name = proto.game_name();
    }
    if (proto.has_server_region()) {
        request.has_server_region = true;
        request.server_region = proto.server_region();
    }
    if (proto.has_lan()) {
        request.has_lan = true;
        request.lan = proto.lan();
    }
    if (proto.has_lan_host_ping_location()) {
        request.has_lan_host_ping_location = true;
        request.lan_host_ping_location = proto.lan_host_ping_location();
    }
    if (proto.has_game_mode()) {
        request.has_game_mode = true;
        request.game_mode = proto.game_mode();
    }
    if (proto.has_bot_difficulty_radiant()) {
        request.has_bot_difficulty_radiant = true;
        request.bot_difficulty_radiant = proto.bot_difficulty_radiant();
    }
    if (proto.has_allow_cheats()) {
        request.has_allow_cheats = true;
        request.allow_cheats = proto.allow_cheats();
    }
    if (proto.has_fill_with_bots()) {
        request.has_fill_with_bots = true;
        request.fill_with_bots = proto.fill_with_bots();
    }
    if (proto.has_allow_spectating()) {
        request.has_allow_spectating = true;
        request.allow_spectating = proto.allow_spectating();
    }
    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    if (proto.has_visibility()) {
        request.has_visibility = true;
        request.visibility = proto.visibility();
    }
    if (proto.has_bot_difficulty_dire()) {
        request.has_bot_difficulty_dire = true;
        request.bot_difficulty_dire = proto.bot_difficulty_dire();
    }
    if (proto.has_bot_radiant()) {
        request.has_bot_radiant = true;
        request.bot_radiant = proto.bot_radiant();
    }
    if (proto.has_bot_dire()) {
        request.has_bot_dire = true;
        request.bot_dire = proto.bot_dire();
    }
}
bool GBE_ParseDotaPracticeLobbySetDetailsBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyDetailsRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbySetDetails proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    GBE_PopulateDotaPracticeLobbyDetailsFromProto(proto, request);
    return request.has_lobby_id;
}
bool GBE_ParseDotaPracticeLobbySetTeamSlotBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbySetTeamSlotRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbySetTeamSlot proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_team()) {
        request.has_team = true;
        request.team = proto.team();
    }
    if (proto.has_slot()) {
        request.has_slot = true;
        request.slot = proto.slot();
    }
    if (proto.has_bot_difficulty()) {
        request.has_bot_difficulty = true;
        request.bot_difficulty = proto.bot_difficulty();
    }
    return request.has_team || request.has_slot || request.has_bot_difficulty;
}
bool GBE_ParseDotaPracticeLobbyKickBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyKickRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyKick proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_account_id())
        return false;

    request.has_account_id = true;
    request.account_id = proto.account_id();
    return true;
}
bool GBE_ParseDotaPracticeLobbyCreateBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyCreateRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyCreate proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    if (proto.has_lobby_details()) {
        GBE_PopulateDotaPracticeLobbyDetailsFromProto(proto.lobby_details(), request.lobby_details);
        request.has_lobby_details = true;
    }
    return request.has_lobby_details || request.has_pass_key;
}
bool GBE_ParseDotaPracticeLobbyJoinBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyJoinRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyJoin proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_lobby_id()) {
        request.has_lobby_id = true;
        request.lobby_id = proto.lobby_id();
    }
    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    return request.has_lobby_id || request.has_pass_key;
}
bool GBE_ParseDotaInviteToLobbyBody(const uint8 *body, size_t body_size, GBE_DotaInviteToLobbyRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgInviteToLobby proto;
    if (proto.ParseFromArray(body, static_cast<int>(body_size))) {
        if (proto.has_steam_id()) {
            request.has_steam_id = true;
            request.steam_id = proto.steam_id();
        }
        if (proto.has_client_version()) {
            request.has_client_version = true;
            request.client_version = proto.client_version();
        }
    }
    if (!request.has_steam_id) {
        uint64 fallback_id = 0;
        if (GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), fallback_id)) {
            request.has_steam_id = true;
            request.steam_id = fallback_id;
        }
    }
    return request.has_steam_id;
}
bool GBE_ParseDotaLobbyInviteResponseBody(const uint8 *body, size_t body_size, GBE_DotaLobbyInviteResponseRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgLobbyInviteResponse proto;
    if (proto.ParseFromArray(body, static_cast<int>(body_size))) {
        if (proto.has_lobby_id()) {
            request.has_lobby_id = true;
            request.lobby_id = proto.lobby_id();
        }
        if (proto.has_accept()) {
            request.has_accept = true;
            request.accept = proto.accept();
        }
        if (proto.has_client_version()) {
            request.has_client_version = true;
            request.client_version = proto.client_version();
        }
        if (proto.has_custom_game_crc()) {
            request.has_custom_game_crc = true;
            request.custom_game_crc = proto.custom_game_crc();
        }
        if (proto.has_custom_game_timestamp()) {
            request.has_custom_game_timestamp = true;
            request.custom_game_timestamp = proto.custom_game_timestamp();
        }
    }
    if (!request.has_lobby_id) {
        uint64 fallback_id = 0;
        if (GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), fallback_id)) {
            request.has_lobby_id = true;
            request.lobby_id = fallback_id;
        }
    }
    return request.has_lobby_id || request.has_accept;
}
bool GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyJoinBroadcastChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    if (proto.has_preferred_description()) {
        request.has_description = true;
        request.description = proto.preferred_description();
    }
    if (proto.has_preferred_country_code()) {
        request.has_country_code = true;
        request.country_code = proto.preferred_country_code();
    }
    if (proto.has_preferred_language_code()) {
        request.has_language_code = true;
        request.language_code = proto.preferred_language_code();
    }
    return true;
}
bool GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTABroadcastChannelUpdate proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    if (proto.has_country_code()) {
        request.has_country_code = true;
        request.country_code = proto.country_code();
    }
    if (proto.has_description()) {
        request.has_description = true;
        request.description = proto.description();
    }
    if (proto.has_language_code()) {
        request.has_language_code = true;
        request.language_code = proto.language_code();
    }
    return true;
}
bool GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyCloseBroadcastChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    return true;
}
bool GBE_ParseDotaJoinChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaJoinChatChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTAJoinChatChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel_name())
        return false;

    request.has_channel_name = true;
    request.channel_name = proto.channel_name();
    if (proto.has_channel_type()) {
        request.has_channel_type = true;
        request.channel_type = proto.channel_type();
    }
    return true;
}
bool GBE_ParseDotaLeaveChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaLeaveChatChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTALeaveChatChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel_id())
        return false;

    request.has_channel_id = true;
    request.channel_id = proto.channel_id();
    return true;
}
bool GBE_ParseDotaChatMessageBody(const uint8 *body, size_t body_size, GBE_DotaChatMessageRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTAChatMessage proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_account_id()) {
        request.has_account_id = true;
        request.account_id = proto.account_id();
    }
    if (proto.has_channel_id()) {
        request.has_channel_id = true;
        request.channel_id = proto.channel_id();
    }
    if (proto.has_persona_name()) {
        request.has_persona_name = true;
        request.persona_name = proto.persona_name();
    }
    if (proto.has_text()) {
        request.has_text = true;
        request.text = proto.text();
    }
    return request.has_channel_id && request.has_text;
}
uint64 GBE_GenerateDotaLobbyId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    for (int attempt = 0; attempt < 64; ++attempt) {
        const uint64 candidate = (generator() & 0x00FFFFFFFFFFFFFFull) | 0x0002000000000000ull;
        std::vector<uint8> encoded;
        if (candidate != 0 && GBE_EncodeVarUint64WithExpectedSize(candidate, GBE_kOldDotaLobbyIdVarint.size(), encoded))
            return candidate;
    }

    return 29799760111995806ull;
}
uint64 GBE_ParseUint64OrZero(const char *text)
{
    if (!text || !*text)
        return 0;

    char *end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (!end || *end != '\0')
        return 0;
    return static_cast<uint64>(value);
}
uint32 GBE_ParseUint32OrZero(const char *text)
{
    const uint64 value = GBE_ParseUint64OrZero(text);
    if (value > UINT32_MAX)
        return 0;
    return static_cast<uint32>(value);
}
uint64 GBE_GenerateDotaChatChannelId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    const uint64 candidate = 0x62E000ull + (generator() & 0x0000000000000FFFull);
    return candidate != 0 ? candidate : 0x62E638ull;
}
uint64 GBE_GenerateDotaPostGameChatChannelId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    const uint64 candidate = 0x62F000ull + (generator() & 0x0000000000000FFFull);
    return candidate != 0 ? candidate : 0x62FEB8ull;
}
uint64 GBE_GenerateDotaMatchId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    for (int attempt = 0; attempt < 128; ++attempt) {
        const uint64 candidate = 0x100000000ull + (generator() & 0x00000003FFFFFFFFull);
        std::vector<uint8> encoded;
        if (candidate != 0 && GBE_EncodeVarUint64WithExpectedSize(candidate, GBE_kOldDotaPracticeLobbyMatchIdVarint.size(), encoded))
            return candidate;
    }

    return 8781757536ull;
}
uint64 GBE_GenerateDotaSOChangeVersion(uint64 lobby_id, uint64 owner_id)
{
    static std::atomic<uint64> so_change_sequence{0};

    const uint64 sequence = so_change_sequence.fetch_add(1, std::memory_order_relaxed) + 1u;
    const uint64 owner_component = owner_id & 0xFFull;
    const uint64 version = lobby_id + 2781515ull + (sequence << 16) + owner_component;
    return version != 0 ? version : sequence;
}
uint64 GBE_GenerateDotaLobbyInviteGid(uint64 lobby_id, uint64 invitee_steam_id, uint64 &cache_version)
{
    cache_version = GBE_GenerateDotaSOChangeVersion(lobby_id, invitee_steam_id);
    return cache_version > 2ull ? cache_version - 2ull : cache_version;
}
bool GBE_BuildDotaPracticeLobbyResponsePayload(uint64 request_job_id, std::string &message)
{
    message.assign(reinterpret_cast<const char *>(GBE_kDotaPracticeLobbyResponseTemplate), sizeof(GBE_kDotaPracticeLobbyResponseTemplate));
    if (message.size() != sizeof(GBE_kDotaPracticeLobbyResponseTemplate) || message.size() < 17)
        return false;

    message[8] = static_cast<char>(0x59);
    std::memcpy(message.data() + 9, &request_job_id, sizeof(request_job_id));
    return true;
}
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
    const std::string &lan_host_ping_location)
{
    std::string member;
    GBE_AppendProtoVarIntField(member, 1u, account_id);
    GBE_AppendProtoBytesField(member, 2u, player_name);

    std::string entry;
    GBE_AppendProtoVarIntField(entry, 1u, lobby_id);
    GBE_AppendProtoBytesField(entry, 5u, member);
    GBE_AppendProtoVarIntField(entry, 6u, requires_pass_key ? 1u : 0u);
    GBE_AppendProtoVarIntField(entry, 7u, account_id);
    GBE_AppendProtoBytesField(entry, 10u, room_name.empty() ? std::string("Lobby") : room_name);
    GBE_AppendProtoVarIntField(entry, 12u, game_mode);
    GBE_AppendProtoVarIntField(entry, 13u, 1u);
    GBE_AppendProtoVarIntField(entry, 14u, player_count == 0u ? 1u : player_count);
    GBE_AppendProtoVarIntField(entry, 16u, max_player_count == 0u ? 10u : max_player_count);
    GBE_AppendProtoVarIntField(entry, 17u, server_region);
    if (!lan_host_ping_location.empty())
        GBE_AppendProtoBytesField(entry, 20u, lan_host_ping_location);
    GBE_AppendProtoVarIntField(entry, 21u, 1u);
    GBE_AppendProtoVarIntField(entry, 22u, 0u);
    return entry;
}
bool GBE_BuildDotaLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message)
{
    std::string body;
    GBE_AppendProtoFixed64Field(body, 11u, UINT64_MAX);
    if (include_entry)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaLobbyListResponse, body, message);
}
bool GBE_BuildDotaLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message)
{
    std::string body;
    GBE_AppendProtoFixed64Field(body, 11u, UINT64_MAX);
    for (const std::string &entry : entries)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaLobbyListResponse, body, message);
}
bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message)
{
    std::string body;
    if (include_entry)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaFriendPracticeLobbyListResponse, body, message);
}
bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message)
{
    std::string body;
    for (const std::string &entry : entries)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaFriendPracticeLobbyListResponse, body, message);
}
bool GBE_BuildDotaPracticeLobbyJoinResponsePayload(bool has_request_job, uint64 request_job_id, uint32 result, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, result);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaPracticeLobbyJoinResponse, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDotaInvitationCreatedPayload(uint64 group_id, uint64 steam_id, bool user_offline, std::string &message)
{
    std::string body;
    if (group_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, group_id);
    if (steam_id != 0)
        GBE_AppendProtoFixed64Field(body, 2u, steam_id);
    GBE_AppendProtoVarIntField(body, 3u, user_offline ? 1u : 0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kGCInvitationCreated, body, message);
}
bool GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
    uint64 lobby_id,
    uint64 inviter_steam_id,
    uint64 invitee_steam_id,
    const std::string &inviter_name,
    const std::vector<std::pair<uint64, std::string>> &members,
    std::string &message)
{
    if (lobby_id == 0 || inviter_steam_id == 0 || invitee_steam_id == 0)
        return false;

    gamecoordinator::dota::CSODOTALobbyInvite invite_proto;
    invite_proto.set_group_id(lobby_id);
    invite_proto.set_sender_id(inviter_steam_id);
    invite_proto.set_sender_name(inviter_name.empty() ? std::string("Lobby Host") : inviter_name);

    bool added_member = false;
    for (const auto &member : members) {
        if (member.first == 0)
            continue;
        auto *member_proto = invite_proto.add_members();
        std::string member_name = member.second;
        if (member_name.empty() && member.first == inviter_steam_id)
            member_name = inviter_name;
        member_proto->set_name(member_name.empty() ? std::string("Lobby Host") : member_name);
        member_proto->set_steam_id(member.first);
        added_member = true;
    }
    if (!added_member) {
        auto *member_proto = invite_proto.add_members();
        member_proto->set_name(inviter_name.empty() ? std::string("Lobby Host") : inviter_name);
        member_proto->set_steam_id(inviter_steam_id);
    }

    uint64 cache_version = 0;
    const uint64 invite_gid = GBE_GenerateDotaLobbyInviteGid(lobby_id, invitee_steam_id, cache_version);
    invite_proto.set_custom_game_id(0u);
    invite_proto.set_invite_gid(invite_gid);
    invite_proto.set_custom_game_crc(0u);
    invite_proto.set_custom_game_timestamp(0u);

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Built 2011 lobby invite lobby_id=%llu invitee=%llu inviter=%llu invite_gid=%llu cache_version=%llu members=%zu",
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(invitee_steam_id),
        static_cast<unsigned long long>(inviter_steam_id),
        static_cast<unsigned long long>(invite_gid),
        static_cast<unsigned long long>(cache_version),
        members.size());

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaCacheSubscribed | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOCacheSubscribed cache_msg;
    auto *invite_entry = cache_msg.add_objects();
    invite_entry->set_type_id(2011);
    invite_entry->add_object_data(invite_proto.SerializeAsString());
    cache_msg.set_version(cache_version);
    auto *owner_soid = cache_msg.mutable_owner_soid();
    owner_soid->set_type(4u);
    owner_soid->set_id(invitee_steam_id);
    (void)cache_msg.AppendToString(&message);
    return true;
}
bool GBE_IsDotaLobbyInviteCacheSubscribedPayload(const std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (GBE_GC_MaskedEMsg(hdr.m_EMsgFlagged) != GBE_kDotaCacheSubscribed)
        return false;

    const size_t body_offset = sizeof(ProtoBufMsgHeader_t) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    for (int object_index = 0; object_index < protomsg.objects_size(); ++object_index) {
        const auto &object = protomsg.objects(object_index);
        if (object.type_id() == 2011 && object.object_data_size() > 0)
            return true;
    }

    return false;
}
bool GBE_BuildDotaOtherJoinedChannelPayload(uint64 channel_id, const std::string &persona_name, uint64 steam_id, std::string &message)
{
    gamecoordinator::dota::CMsgDOTAOtherJoinedChatChannel proto;
    proto.set_channel_id(channel_id);
    if (!persona_name.empty())
        proto.set_persona_name(persona_name);
    proto.set_steam_id(steam_id);
    proto.set_status(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaOtherJoinedChannel, proto.SerializeAsString(), message);
}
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
    std::string &message)
{
    const std::string leaver_state = GBE_BuildDota7034LeaverStatePayload(lobby_state, game_state);
    const bool include_draft = (lobby_state >= 2u && game_state >= 2u);
    std::vector<uint64> connected_steam_ids;
    std::vector<uint64> disconnected_steam_ids;

    std::string body;

    auto append_connected_player = [&](uint64 player_steam_id, uint32 hero_id, uint32 team, uint32 slot) {
        if (player_steam_id == 0ull || std::find(connected_steam_ids.begin(), connected_steam_ids.end(), player_steam_id) != connected_steam_ids.end())
            return;

        std::string player;
        GBE_AppendProtoFixed64Field(player, 1u, player_steam_id);
        if (request_shape.has_connected_steam_id && request_shape.connected_steam_id == player_steam_id && request_shape.has_connected_hero_id && request_shape.connected_hero_id != 0u)
            GBE_AppendProtoVarIntField(player, 2u, request_shape.connected_hero_id);
        else if (hero_id != 0u)
            GBE_AppendProtoVarIntField(player, 2u, hero_id);
        GBE_AppendProtoBytesField(player, 3u, leaver_state);
        GBE_AppendProtoVarIntField(player, 4u, 0u);
        GBE_AppendProtoBytesField(body, 1u, player);
        connected_steam_ids.push_back(player_steam_id);

        if (include_draft) {
            std::string draft;
            GBE_AppendProtoFixed64Field(draft, 1u, player_steam_id);
            GBE_AppendProtoVarIntField(draft, 2u, team);
            GBE_AppendProtoVarIntField(draft, 3u, slot > 0u ? (slot - 1u) : 0u);
            GBE_AppendProtoBytesField(body, 16u, draft);
        }
    };

    auto append_disconnected_player = [&](uint64 player_steam_id, uint32 disconnected_lobby_state, uint32 disconnected_game_state) {
        if (player_steam_id == 0ull || std::find(disconnected_steam_ids.begin(), disconnected_steam_ids.end(), player_steam_id) != disconnected_steam_ids.end())
            return;

        std::string disconnected_player;
        GBE_AppendProtoFixed64Field(disconnected_player, 1u, player_steam_id);
        GBE_AppendProtoBytesField(disconnected_player, 3u, GBE_BuildDota7034LeaverStatePayload(disconnected_lobby_state, disconnected_game_state));
        GBE_AppendProtoVarIntField(disconnected_player, 4u, 0u);
        GBE_AppendProtoBytesField(body, 7u, disconnected_player);
        disconnected_steam_ids.push_back(player_steam_id);
    };

    if (request_shape.has_connected_player || request_shape.has_disconnected_player) {
        if (request_shape.has_connected_steam_id && request_shape.connected_steam_id != 0ull) {
            uint32 hero_id = 0u;
            uint32 team = owner_team;
            uint32 slot = owner_slot;
            for (const GBE_DotaLobbyMemberState &member : members) {
                if (member.steam_id == request_shape.connected_steam_id) {
                    hero_id = member.hero_id;
                    team = member.team;
                    slot = member.slot;
                    break;
                }
            }
            append_connected_player(request_shape.connected_steam_id, hero_id, team, slot);
        }

        if (request_shape.has_disconnected_steam_id && request_shape.disconnected_steam_id != 0ull) {
            const uint32 disconnected_lobby_state = request_shape.has_disconnected_lobby_state ? request_shape.disconnected_lobby_state : lobby_state;
            const uint32 disconnected_game_state = request_shape.has_disconnected_game_state ? request_shape.disconnected_game_state : game_state;
            append_disconnected_player(request_shape.disconnected_steam_id, disconnected_lobby_state, disconnected_game_state);
        }
    } else {
        append_connected_player(steam_id, 0u, owner_team, owner_slot);
        for (const GBE_DotaLobbyMemberState &member : members) {
            if (member.steam_id == 0ull || member.steam_id == steam_id)
                continue;

            if (member.connected)
                append_connected_player(member.steam_id, member.hero_id, member.team, member.slot);
            else
                append_disconnected_player(member.steam_id, lobby_state, game_state);
        }
    }

    GBE_AppendProtoVarIntField(body, 2u, game_state);
    if (request_shape.has_first_blood_happened)
        GBE_AppendProtoVarIntField(body, 6u, request_shape.first_blood_happened);
    GBE_AppendProtoVarIntField(body, 8u, request_shape.has_send_reason ? request_shape.send_reason : 2u);
    if (request_shape.has_radiant_kills)
        GBE_AppendProtoVarIntField(body, 11u, request_shape.radiant_kills);
    if (request_shape.has_dire_kills)
        GBE_AppendProtoVarIntField(body, 12u, request_shape.dire_kills);
    if (request_shape.has_radiant_lead)
        GBE_AppendProtoVarIntField(body, 14u, request_shape.radiant_lead);
    if (request_shape.has_building_state)
        GBE_AppendProtoVarIntField(body, 15u, request_shape.building_state);
    if (request_shape.has_disconnected_player && (!request_shape.has_disconnected_steam_id || request_shape.disconnected_steam_id == steam_id)) {
        uint32 disconnected_lobby_state = request_shape.has_disconnected_lobby_state ? request_shape.disconnected_lobby_state : lobby_state;
        uint32 disconnected_game_state = request_shape.has_disconnected_game_state ? request_shape.disconnected_game_state : game_state;
        if (disconnected_lobby_state < lobby_state)
            disconnected_lobby_state = lobby_state;
        if (disconnected_game_state < game_state)
            disconnected_game_state = game_state;

        append_disconnected_player(steam_id, disconnected_lobby_state, disconnected_game_state);
    }

    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7034u, has_request_job, request_job_id, body, message);
}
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
    std::string &message)
{
    gamecoordinator::dota::CMsgDOTAJoinChatChannelResponse proto;
    proto.set_response(0u);
    proto.set_channel_name(channel_name);
    proto.set_channel_id(channel_id);
    proto.set_max_members(200u);

    std::vector<uint64> written_members;
    auto append_channel_member = [&](uint64 member_steam_id, const std::string &member_name) {
        if (member_steam_id == 0 || std::find(written_members.begin(), written_members.end(), member_steam_id) != written_members.end())
            return;

        const std::string effective_member_name = member_name.empty() ? std::to_string(member_steam_id) : member_name;
        auto *member = proto.add_members();
        member->set_steam_id(member_steam_id);
        member->set_persona_name(effective_member_name);
        member->set_channel_user_id(0u);
        written_members.push_back(member_steam_id);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Added 7010 chat member channel_id=%llu steam_id=%llu persona=%s",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(member_steam_id),
            effective_member_name.c_str()
        );
    };

    auto resolve_member_name = [&](const GBE_DotaLobbyMemberState &channel_member) -> std::string {
        if (channel_member.steam_id == steam_id)
            return player_name;
        if (channel_member.steam_id == owner_steam_id && !owner_name.empty())
            return owner_name;

        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking && generic_lobby_id != 0ull) {
            CSteamID generic_lobby((uint64)generic_lobby_id);
            CSteamID member_id((uint64)channel_member.steam_id);
            if (generic_lobby.IsLobby() && member_id.IsValid()) {
                const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby, member_id, GBE_kDotaGenericLobbyMemberNameKey);
                if (generic_name && generic_name[0] != '\0')
                    return std::string(generic_name);
            }
        }

        if (steam_client && steam_client->steam_friends) {
            const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(CSteamID((uint64)channel_member.steam_id));
            if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                return std::string(friend_name);
        }

        if (!channel_member.name.empty())
            return channel_member.name;

        return std::to_string(channel_member.steam_id);
    };

    for (const GBE_DotaLobbyMemberState &channel_member : channel_members) {
        if (channel_member.steam_id == steam_id) {
            append_channel_member(channel_member.steam_id, player_name);
            break;
        }
    }
    append_channel_member(steam_id, player_name);

    for (const GBE_DotaLobbyMemberState &channel_member : channel_members) {
        if (channel_member.steam_id == steam_id)
            continue;
        append_channel_member(channel_member.steam_id, resolve_member_name(channel_member));
    }

    proto.set_channel_type(channel_type);
    proto.set_result(0u);
    proto.set_channel_user_id(0u);
    proto.set_special_privileges(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaJoinChatChannelResponse, proto.SerializeAsString(), message);
}
bool GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
    uint64 steam_id,
    uint64 channel_id,
    const std::string &channel_name,
    const std::string &player_name,
    std::string &message)
{
    gamecoordinator::dota::CMsgDOTAJoinChatChannelResponse proto;
    proto.set_response(0u);
    proto.set_channel_name(channel_name);
    proto.set_channel_id(channel_id);
    proto.set_max_members(200u);

    auto *member = proto.add_members();
    member->set_steam_id(steam_id);
    member->set_persona_name(player_name);
    member->set_channel_user_id(0u);

    proto.set_channel_type(18u);
    proto.set_result(0u);
    proto.set_gc_initiated_join(true);
    proto.set_channel_user_id(0u);
    proto.set_special_privileges(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaJoinChatChannelResponse, proto.SerializeAsString(), message);
}
bool GBE_BuildDotaOtherLeftChannelPayload(uint64 channel_id, uint64 steam_id, std::string &message)
{
    gamecoordinator::dota::CMsgDOTAOtherLeftChatChannel proto;
    proto.set_channel_id(channel_id);
    proto.set_steam_id(steam_id);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaOtherLeftChannel, proto.SerializeAsString(), message);
}
bool GBE_BuildDotaChatMessagePayload(
    const std::string &request_body,
    const GBE_DotaChatMessageRequest &request,
    uint64 channel_id,
    uint32 account_id,
    const std::string &persona_name,
    std::string &message)
{
    (void)request;
    std::string body;
    bool saw_channel_id = false;
    bool saw_persona_name = false;

    GBE_AppendProtoVarIntField(body, 1u, account_id);

    size_t offset = 0;
    while (offset < request_body.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(request_body.data()),
                request_body.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number == 1u) {
            continue;
        }

        if (field_number == 2u && wire_type == 0u) {
            saw_channel_id = true;
            GBE_AppendProtoVarIntField(body, 2u, channel_id);
            continue;
        }

        if (field_number == 3u) {
            saw_persona_name = true;
            if (!persona_name.empty())
                GBE_AppendProtoBytesField(body, 3u, persona_name);
            else
                body.append(request_body.data() + field_offset, field_end - field_offset);
            continue;
        }

        body.append(request_body.data() + field_offset, field_end - field_offset);
    }

    if (!saw_channel_id)
        GBE_AppendProtoVarIntField(body, 2u, channel_id);
    if (!saw_persona_name && !persona_name.empty())
        GBE_AppendProtoBytesField(body, 3u, persona_name);

    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaChatMessage, body, message);
}
bool GBE_IsDotaOtherLeftChannelPayloadForChannel(const std::string &message, uint64 channel_id)
{
    if (message.size() < 8u)
        return false;

    const uint8 *bytes = reinterpret_cast<const uint8 *>(message.data());
    uint32 inner_emsg = 0;
    uint32 header_length = 0;
    std::memcpy(&inner_emsg, bytes, sizeof(inner_emsg));
    std::memcpy(&header_length, bytes + sizeof(inner_emsg), sizeof(header_length));
    if (GBE_GC_MaskedEMsg(inner_emsg) != GBE_kDotaOtherLeftChannel)
        return false;

    const size_t body_offset = 8u + header_length;
    if (body_offset > message.size())
        return false;

    gamecoordinator::dota::CMsgDOTAOtherLeftChatChannel proto;
    if (!proto.ParseFromArray(bytes + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;
    return proto.has_channel_id() && proto.channel_id() == channel_id;
}
bool GBE_BuildDotaLobbyCacheUnsubscribedPayload(uint64 lobby_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheUnsubscribed, body, message);
}
bool GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(uint32 owner_type, uint64 owner_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, owner_type);
    GBE_AppendProtoVarIntField(owner_soid, 2u, owner_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheUnsubscribed, body, message);
}
bool GBE_BuildDotaRemoveLobbyInvitePayload(uint64 lobby_id, uint64 owner_steam_id, std::string &message)
{
    std::string invite_key;
    GBE_AppendProtoVarIntField(invite_key, 1u, lobby_id);

    std::string removed_object;
    GBE_AppendProtoVarIntField(removed_object, 1u, 2011u);
    GBE_AppendProtoBytesField(removed_object, 2u, invite_key);

    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 4u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, owner_steam_id);

    std::string body;
    GBE_AppendProtoFixed64Field(body, 3u, GBE_GenerateDotaSOChangeVersion(lobby_id, owner_steam_id));
    GBE_AppendProtoBytesField(body, 5u, removed_object);
    GBE_AppendProtoBytesField(body, 6u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPracticeLobbyDetailsUpdate, body, message);
}
bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(uint64 lobby_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribedUpToDate, body, message);
}
bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
    uint64 lobby_id,
    bool has_version,
    uint64 version,
    bool has_service_id,
    uint32 service_id,
    const std::vector<uint32> &service_list,
    bool has_sync_version,
    uint64 sync_version,
    std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    if (has_version)
        GBE_AppendProtoFixed64Field(body, 1u, version);
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    if (has_service_id)
        GBE_AppendProtoVarIntField(body, 3u, service_id);
    for (uint32 listed_service_id : service_list)
        GBE_AppendProtoVarIntField(body, 4u, listed_service_id);
    if (has_sync_version)
        GBE_AppendProtoFixed64Field(body, 5u, sync_version);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribedUpToDate, body, message);
}
bool GBE_BuildDotaPracticeLobbyKickedPopupPayload(std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPopup, body, message);
}
bool GBE_BuildDotaDestroyLobbyResponsePayload(uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 0u);
    return GBE_BuildDotaJobReplyPayload(GBE_kDotaDestroyLobbyResponse, request_job_id, body, message);
}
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
    std::string &object_2014)
{
    static const uint8 GBE_kDotaLobbyField62Value[] = { 0x08, 0xF5, 0x44, 0x12, 0x02, 0x08, 0x00 };

    const std::vector<GBE_DotaLobbyMemberState> effective_members = GBE_BuildDotaLobbyMembers(
        steam_id,
        extra_startup_account_id,
        owner_team,
        owner_slot,
        owner_hero_id,
        true,
        members);

    if (!GBE_BuildDotaServerLobbyObject2015(effective_members.size(), extra_startup_account_id, object_2015))
        object_2015.clear();

    GBE_BuildDotaServerStaticLobbyObject2016(extra_startup_account_id, steam_id, game_mode, effective_members, object_2016);

    const std::string normalized_connect = GBE_NormalizeDotaPracticeLobbyConnect(connect);

    object_2004.clear();
    GBE_AppendProtoVarIntField(object_2004, 1, lobby_id);
    GBE_AppendProtoVarIntField(object_2004, 3, game_mode);
    GBE_AppendProtoVarIntField(object_2004, 4, lobby_state);
    if (!normalized_connect.empty())
        GBE_AppendProtoBytesField(object_2004, 5, normalized_connect);
    if (server_id != 0)
        GBE_AppendProtoFixed64Field(object_2004, 6, server_id);
    GBE_AppendProtoFixed64Field(object_2004, 11, steam_id);
    GBE_AppendProtoVarIntField(object_2004, 12, 1u);
    GBE_AppendProtoVarIntField(object_2004, 13, allow_cheats ? 1u : 0u);
    GBE_AppendProtoVarIntField(object_2004, 14, fill_with_bots ? 1u : 0u);
    GBE_AppendProtoBytesField(object_2004, 16, room_name);
    if (lobby_state != 0u) {
        GBE_AppendProtoBytesField(object_2004, 17, GBE_BuildDotaLobbyTeamDetailsPayload(true));
        GBE_AppendProtoBytesField(object_2004, 17, GBE_BuildDotaLobbyTeamDetailsPayload(false));
    }
    GBE_AppendProtoVarIntField(object_2004, 21, server_region);
    if (lobby_state != 0u || lobby_game_state != 0u)
        GBE_AppendProtoVarIntField(object_2004, 22, lobby_game_state);
    GBE_AppendProtoVarIntField(object_2004, 28, 0u);
    if (match_id != 0)
        GBE_AppendProtoVarIntField(object_2004, 30, match_id);
    GBE_AppendProtoVarIntField(object_2004, 31, allow_spectating ? 1u : 0u);
    GBE_AppendProtoVarIntField(object_2004, 36, bot_difficulty_radiant);
    GBE_AppendProtoBytesField(object_2004, 39, pass_key);
    GBE_AppendProtoVarIntField(object_2004, 42, 0u);
    GBE_AppendProtoVarIntField(object_2004, 43, 0u);
    GBE_AppendProtoVarIntField(object_2004, 44, 0u);
    GBE_AppendProtoVarIntField(object_2004, 46, 0u);
    GBE_AppendProtoVarIntField(object_2004, 47, 0u);
    GBE_AppendProtoVarIntField(object_2004, 48, 0u);
    GBE_AppendProtoVarIntField(object_2004, 51, 0u);
    GBE_AppendProtoVarIntField(object_2004, 53, 0u);
    GBE_AppendProtoVarIntField(object_2004, 57, lan ? 1u : 0u);
    if (has_broadcast_channel) {
        std::string broadcast_info;
        GBE_AppendProtoVarIntField(broadcast_info, 1, broadcast_channel_id);
        GBE_AppendProtoBytesField(broadcast_info, 2, broadcast_country_code);
        GBE_AppendProtoBytesField(broadcast_info, 3, broadcast_description);
        GBE_AppendProtoBytesField(broadcast_info, 4, broadcast_language_code);
        GBE_AppendProtoBytesField(object_2004, 58, broadcast_info);
    }
    GBE_AppendProtoBytesField(object_2004, 62, std::string(reinterpret_cast<const char *>(GBE_kDotaLobbyField62Value), sizeof(GBE_kDotaLobbyField62Value)));
    if (lobby_state == 2u && lobby_game_state >= 1u)
        GBE_AppendProtoVarIntField(object_2004, 65, 0u);
    if (lobby_state == 3u && lobby_game_state == 6u)
        GBE_AppendProtoVarIntField(object_2004, 70, 2u);
    GBE_AppendProtoVarIntField(object_2004, 75, visibility);
    GBE_AppendProtoVarIntField(object_2004, 82, 0u);
    if (game_start_time != 0)
        GBE_AppendProtoVarIntField(object_2004, 87, game_start_time);
    GBE_AppendProtoVarIntField(object_2004, 88, 0u);
    GBE_AppendProtoVarIntField(object_2004, 93, bot_difficulty_dire);
    GBE_AppendProtoVarIntField(object_2004, 94, bot_radiant);
    GBE_AppendProtoVarIntField(object_2004, 95, bot_dire);
    GBE_AppendProtoVarIntField(object_2004, 97, 0u);
    if (lobby_state != 0u) {
        GBE_AppendProtoVarIntField(object_2004, 103, 0u);
        GBE_AppendProtoVarIntField(object_2004, 104, 0u);
    }
    if (!lan_host_ping_location.empty())
        GBE_AppendProtoBytesField(object_2004, 109, lan_host_ping_location);
    GBE_AppendProtoVarIntField(object_2004, 110, 0u);
    if (lobby_state == 3u && lobby_game_state == 6u && game_start_time != 0) {
        const uint32 now = static_cast<uint32>(std::time(nullptr));
        GBE_AppendProtoVarIntField(object_2004, 111, now > game_start_time ? (now - game_start_time) : 0u);
    }
    GBE_AppendProtoVarIntField(object_2004, 113, 0u);

    for (const GBE_DotaLobbyMemberState &member : effective_members) {
        std::string member_state;
        GBE_BuildDotaLobbyMemberObject2004(member, lobby_state, lobby_game_state, member_state);
        if (!member_state.empty())
            GBE_AppendProtoBytesField(object_2004, 120, member_state);
    }

    for (size_t i = 0; i < effective_members.size(); ++i) {
        if (effective_members[i].steam_id == 0ull) {
            GBE_AppendProtoVarIntField(object_2004, 123, static_cast<uint64>(i));
        } else if (effective_members[i].leaver_status >= 5u) {
            // ABANDONED or worse -> left_member_indices (field 122)
            GBE_AppendProtoVarIntField(object_2004, 122, static_cast<uint64>(i));
        } else {
            // Active or disconnected -> member_indices (field 121)
            GBE_AppendProtoVarIntField(object_2004, 121, static_cast<uint64>(i));
        }
    }
    GBE_AppendProtoVarIntField(object_2004, 127, 0u);
    GBE_AppendProtoVarIntField(object_2004, 128, GBE_kDotaLobbyField128Value);

    GBE_BuildDotaStaticLobbyObject2014(player_name, effective_members, object_2014, steam_id);
}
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
    std::string &message)
{
    std::string object_2015;
    std::string object_2016;
    std::string object_2004;
    std::string object_2014;
    GBE_BuildDotaPracticeLobbySOObjectData(
        steam_id,
        lobby_id,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        members,
        has_broadcast_channel,
        broadcast_channel_id,
        broadcast_country_code,
        broadcast_description,
        broadcast_language_code,
        pass_key,
        extra_startup_account_id,
        object_2015,
        object_2016,
        object_2004,
        object_2014);

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaCacheSubscribed | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOCacheSubscribed protomsg;
    auto *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    auto object_2004_entry = protomsg.add_objects();
    object_2004_entry->set_type_id(2004);
    object_2004_entry->add_object_data(object_2004);

    auto object_2015_entry = protomsg.add_objects();
    object_2015_entry->set_type_id(2015);
    object_2015_entry->add_object_data(object_2015);

    auto object_2013_entry = protomsg.add_objects();
    object_2013_entry->set_type_id(2013);
    object_2013_entry->add_object_data(std::string());

    auto object_2014_entry = protomsg.add_objects();
    object_2014_entry->set_type_id(2014);
    object_2014_entry->add_object_data(object_2014);

    auto object_2016_entry = protomsg.add_objects();
    object_2016_entry->set_type_id(2016);
    object_2016_entry->add_object_data(object_2016);

    protomsg.AppendToString(&message);
    return true;
}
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
    std::string &message)
{
    if (steam_id == 0 || lobby_id == 0)
        return false;

    std::string object_2015;
    std::string object_2016;
    std::string object_2004;
    std::string object_2014;
    GBE_BuildDotaPracticeLobbySOObjectData(
        steam_id,
        lobby_id,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        members,
        has_broadcast_channel,
        broadcast_channel_id,
        broadcast_country_code,
        broadcast_description,
        broadcast_language_code,
        pass_key,
        extra_startup_account_id,
        object_2015,
        object_2016,
        object_2004,
        object_2014);

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOMultipleObjects protomsg;
    auto *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    auto object_2014_entry = protomsg.add_objects();
    object_2014_entry->set_type_id(2014);
    object_2014_entry->set_object_data(object_2014);

    if (include_server_lobby_placeholder) {
        auto object_2013_entry = protomsg.add_objects();
        object_2013_entry->set_type_id(2013);
        object_2013_entry->set_object_data(std::string());
    }

    auto object_2015_entry = protomsg.add_objects();
    object_2015_entry->set_type_id(2015);
    object_2015_entry->set_object_data(object_2015);

    auto object_2004_entry = protomsg.add_objects();
    object_2004_entry->set_type_id(2004);
    object_2004_entry->set_object_data(object_2004);

    auto object_2016_entry = protomsg.add_objects();
    object_2016_entry->set_type_id(2016);
    object_2016_entry->set_object_data(object_2016);

    protomsg.AppendToString(&message);
    return true;
}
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
    std::string &message)
{
    (void)has_broadcast_channel;
    (void)broadcast_channel_id;
    (void)broadcast_country_code;
    (void)broadcast_description;
    (void)broadcast_language_code;

    const uint32 startup_account_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(account_id, lobby_state, lobby_game_state);

    if (GBE_IsDotaPracticeLobbyPrelaunchState(server_id, match_id, game_start_time, connect)) {
        std::string object_2015;
        std::string object_2016;
        std::string object_2004;
        std::string object_2014;
        std::string body;

        GBE_BuildDotaPracticeLobbySOObjectData(
            steam_id,
            lobby_id,
            lobby_state,
            lobby_game_state,
            server_id,
            match_id,
            game_start_time,
            connect,
            player_name,
            room_name,
            game_mode,
            server_region,
            lan,
            lan_host_ping_location,
            allow_cheats,
            fill_with_bots,
            allow_spectating,
            visibility,
            bot_difficulty_radiant,
            bot_difficulty_dire,
            bot_radiant,
            bot_dire,
            owner_team,
            owner_slot,
            owner_hero_id,
            members,
            has_broadcast_channel,
            broadcast_channel_id,
            broadcast_country_code,
            broadcast_description,
            broadcast_language_code,
            pass_key,
            startup_account_id,
            object_2015,
            object_2016,
            object_2004,
            object_2014);

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2014u);
            GBE_AppendProtoBytesField(update, 2, object_2014);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2016u);
            GBE_AppendProtoBytesField(update, 2, object_2016);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2015u);
            GBE_AppendProtoBytesField(update, 2, object_2015);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2013u);
            GBE_AppendProtoBytesField(update, 2, std::string());
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2004u);
            GBE_AppendProtoBytesField(update, 2, object_2004);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        GBE_AppendProtoFixed64Field(body, 3, GBE_kDotaLobbyDetailsTimestamp);

        {
            std::string lobby_ref;
            GBE_AppendProtoVarIntField(lobby_ref, 1, 3u);
            GBE_AppendProtoVarIntField(lobby_ref, 2, lobby_id);
            GBE_AppendProtoBytesField(body, 6, lobby_ref);
        }

        message.clear();
        GBE_AppendLittleEndian32(message, GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask);
        GBE_AppendLittleEndian32(message, 0u);
        message.append(body);
        return GBE_ForceDotaLobbyUpdateOwnerSOID(message, lobby_id);
    }

    if (GBE_BuildDotaPracticeLobbyDetailsUpdatePurePayload(
            steam_id,
            lobby_id,
            lobby_state,
            lobby_game_state,
            server_id,
            match_id,
            game_start_time,
            connect,
            player_name,
            room_name,
            game_mode,
            server_region,
            lan,
            lan_host_ping_location,
            allow_cheats,
            fill_with_bots,
            allow_spectating,
            visibility,
            bot_difficulty_radiant,
            bot_difficulty_dire,
            bot_radiant,
            bot_dire,
            owner_team,
            owner_slot,
            owner_hero_id,
            members,
            has_broadcast_channel,
            broadcast_channel_id,
            broadcast_country_code,
            broadcast_description,
            broadcast_language_code,
            pass_key,
            startup_account_id,
            true,
            message)) {
        return true;
    }

    return GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
        GBE_kDotaOfficial032PracticeLobby26Hex,
        "current direct 26 details update",
        account_id,
        steam_id,
        lobby_id,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        pass_key,
        lobby_state,
        lobby_game_state,
        startup_account_id != 0u,
        startup_account_id,
        message);
}
