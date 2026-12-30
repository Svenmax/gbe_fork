#include "dota2/dota_lobby_service.h"
#include "dota2/dota_so_proto_builders.h"

namespace gbe::dota::lobby {

bool ApplyDetails(DotaLobbyState &lobby, const GBE_DotaPracticeLobbyDetailsRequest &request)
{
    bool changed = false;
    auto apply = [&](auto &field, bool present, const auto &value) {
        if (present && field != value) {
            field = value;
            changed = true;
        }
    };
    apply(lobby.room_name, request.has_room_name, request.room_name);
    apply(lobby.server_region, request.has_server_region, request.server_region);
    apply(lobby.lan, request.has_lan, request.lan);
    apply(lobby.lan_host_ping_location, request.has_lan_host_ping_location, request.lan_host_ping_location);
    apply(lobby.game_mode, request.has_game_mode, request.game_mode);
    apply(lobby.allow_cheats, request.has_allow_cheats, request.allow_cheats);
    apply(lobby.fill_with_bots, request.has_fill_with_bots, request.fill_with_bots);
    apply(lobby.allow_spectating, request.has_allow_spectating, request.allow_spectating);
    apply(lobby.pass_key, request.has_pass_key, request.pass_key);
    apply(lobby.visibility, request.has_visibility, request.visibility);
    apply(lobby.bot_difficulty_radiant, request.has_bot_difficulty_radiant, request.bot_difficulty_radiant);
    apply(lobby.bot_difficulty_dire, request.has_bot_difficulty_dire, request.bot_difficulty_dire);
    apply(lobby.bot_radiant, request.has_bot_radiant, request.bot_radiant);
    apply(lobby.bot_dire, request.has_bot_dire, request.bot_dire);
    return changed;
}

uint32 CountPlayers(const DotaLobbyState &lobby) noexcept {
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

DotaLobbyState Create(uint64 id, const Player &host, const GBE_DotaPracticeLobbyCreateRequest &request)
{
    DotaLobbyState created{};
    created.valid = true;
    created.active = true;
    created.lobby_id = id;
    created.lan = true;
    created.fill_with_bots = true;
    created.bot_difficulty_dire = 4;
    created.owner_steam_id = host.steam_id;
    created.owner_account_id = host.account_id;
    created.owner_name = host.name;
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

    if (request.has_lobby_details)
        ApplyDetails(created, request.lobby_details);
    if (request.has_pass_key && created.pass_key.empty())
        created.pass_key = request.pass_key;
    return created;
}

void Join(DotaLobbyState &s, const Player &local, const GBE_DotaPracticeLobbyJoinRequest &request,
          const DotaLobbyState *discovered)
{
    const bool same_lobby = s.active && s.lobby_id &&
        (!request.has_lobby_id || !request.lobby_id || s.lobby_id == request.lobby_id);
    if (discovered) {
        // The first 24 must reflect the same room settings, owner and roster
        // as subsequent LAN updates. A repeated join keeps local match state.
        if (!same_lobby || s.generic_lobby_id != discovered->generic_lobby_id)
            s = *discovered;
    } else if (!same_lobby) {
        s = DotaLobbyState{};
        s.active = true;
        s.lobby_id = request.has_lobby_id && request.lobby_id ? request.lobby_id : GBE_GenerateDotaLobbyId();
        s.owner_steam_id = local.steam_id;
        s.owner_account_id = local.account_id;
        s.owner_name = local.name;
        s.owner_team = GBE_kDotaTeamGoodGuys;
        s.owner_slot = 1u;
        s.game_mode = 2u;
        s.server_region = 15u;
        s.allow_spectating = true;
        s.bot_difficulty_dire = 4u;
        s.room_name = "Lobby";
    }

    if (!GBE_DotaLobbyMembersContainSteamId(s.members, local.steam_id)) {
        auto &member = s.members.emplace_back();
        member.steam_id = local.steam_id;
        member.account_id = local.account_id;
        member.name = local.name;
        const bool owner = s.owner_steam_id == local.steam_id;
        member.team = owner ? s.owner_team : GBE_kDotaTeamPlayerPool;
        member.slot = owner ? s.owner_slot : 0u;
        member.hero_id = owner ? s.owner_hero_id : 0u;
        member.connected = owner && s.owner_connected;
    }

    if (!discovered && request.has_pass_key)
        s.pass_key = request.pass_key;
}

void SetSlot(DotaLobbyState &s, const Player &local, const GBE_DotaPracticeLobbySetTeamSlotRequest &request)
{
    const bool local_is_owner = (local.steam_id != 0ull && local.steam_id == s.owner_steam_id);
    if (local_is_owner) {
        if (request.has_team)
            s.owner_team = request.team;
        if (request.has_slot)
            s.owner_slot = request.slot;
    }
    bool updated_local_member = false;
    for (GBE_DotaLobbyMemberState &member : s.members) {
        if (member.steam_id != local.steam_id)
            continue;
        if (request.has_team)
            member.team = request.team;
        if (request.has_slot)
            member.slot = request.slot;
        if (member.name.empty())
            member.name = local.name;
        updated_local_member = true;
        break;
    }
    if (!updated_local_member) {
        GBE_DotaLobbyMemberState member{};
        member.steam_id = local.steam_id;
        member.account_id = local.account_id;
        member.team = request.has_team ? request.team : GBE_kDotaTeamPlayerPool;
        member.slot = request.has_slot ? request.slot : 0u;
        member.connected = s.state == 3u;
        member.name = local.name;
        GBE_UpsertDotaLobbyMember(s.members, member);
    }
    if (request.has_bot_difficulty) {
        const uint32 bot_team = request.has_team ? request.team : s.owner_team;
        if (GBE_IsDotaDireTeam(bot_team))
            s.bot_difficulty_dire = request.bot_difficulty;
        else
            s.bot_difficulty_radiant = request.bot_difficulty;
    }
}

uint64 FindPlayer(const DotaLobbyState &room, uint32 account_id)
{
    for (const auto &member : room.members) {
        if (!member.steam_id)
            continue;
        const auto id = member.account_id ? member.account_id : CSteamID(member.steam_id).GetAccountID();
        if (id == account_id)
            return member.steam_id;
    }
    return 0;
}

void VacateSlot(DotaLobbyState &room, uint64 steam_id)
{
    // Keep SO indices stable and remove only the person matchmaking actually kicked.
    for (auto &member : room.members) {
        if (member.steam_id == steam_id) {
            member = {};
            return;
        }
    }
}

} // namespace gbe::dota::lobby
