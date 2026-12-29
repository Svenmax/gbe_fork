#include "dota2/dota_lobby_kv.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <string_view>
#include <net.pb.h>

namespace gbe::dota::lan {
namespace {

using Values = google::protobuf::Map<std::string, std::string>;
using Members = std::vector<GBE_DotaLobbyMemberState>;

// Match the case-insensitive Steam API, with a fast path for the published spelling.
// An absent key means "not received". An empty value can explicitly clear a string.
const std::string *Find(const Values &values, const char *key) {
    auto it = values.find(key);
    if (it != values.end())
        return &it->second;
    const std::string_view name(key);
    for (const auto &[other, value] : values) {
        if (std::equal(other.begin(), other.end(), name.begin(), name.end(),
                       [](unsigned char a, unsigned char b) { return std::tolower(a) == b; }))
            return &value;
    }
    return nullptr;
}

template<typename T>
void Read(const Values &values, const char *key, T &target) {
    const auto *text = Find(values, key);
    if (!text || text->empty())
        return;
    T parsed{};
    const auto *last = text->data() + text->size();
    auto result = std::from_chars(text->data(), last, parsed);
    if (result.ec == std::errc{} && result.ptr == last)
        target = parsed;
}

void Read(const Values &values, const char *key, bool &target) {
    uint32 value = target;
    Read(values, key, value);
    target = value != 0;
}

void Read(const Values &values, const char *key, std::string &target) {
    if (const auto *text = Find(values, key))
        target = *text;
}

// The same list drives publication, discovery, guest refresh and change detection.
template<typename Fn>
void Settings(Fn visit) {
    visit(GBE_kDotaGenericLobbyRoomNameKey, &DotaLobbyState::room_name);
    visit(GBE_kDotaGenericLobbyGameModeKey, &DotaLobbyState::game_mode);
    visit(GBE_kDotaGenericLobbyServerRegionKey, &DotaLobbyState::server_region);
    visit(GBE_kDotaGenericLobbyLanKey, &DotaLobbyState::lan);
    visit(GBE_kDotaGenericLobbyLanPingKey, &DotaLobbyState::lan_host_ping_location);
    visit(GBE_kDotaGenericLobbyPassKeyKey, &DotaLobbyState::pass_key);
    visit(GBE_kDotaGenericLobbyAllowCheatsKey, &DotaLobbyState::allow_cheats);
    visit(GBE_kDotaGenericLobbyFillWithBotsKey, &DotaLobbyState::fill_with_bots);
    visit(GBE_kDotaGenericLobbyAllowSpectatingKey, &DotaLobbyState::allow_spectating);
    visit(GBE_kDotaGenericLobbyVisibilityKey, &DotaLobbyState::visibility);
    visit(GBE_kDotaGenericLobbyBotDifficultyRadiantKey, &DotaLobbyState::bot_difficulty_radiant);
    visit(GBE_kDotaGenericLobbyBotDifficultyDireKey, &DotaLobbyState::bot_difficulty_dire);
    visit(GBE_kDotaGenericLobbyBotRadiantKey, &DotaLobbyState::bot_radiant);
    visit(GBE_kDotaGenericLobbyBotDireKey, &DotaLobbyState::bot_dire);
    visit(GBE_kDotaGenericLobbyTvSecretCodeKey, &DotaLobbyState::tv_secret_code);
    visit(GBE_kDotaGenericLobbyTvPortKey, &DotaLobbyState::tv_port);
}

template<typename T>
std::string Encode(T value) { return std::to_string(value); }
const std::string &Encode(const std::string &value) { return value; }

bool ReadRuntime(const Values &values, DotaLobbyState &lobby) {
    uint64 match = lobby.match_id;
    uint32 state = lobby.state;
    uint32 game = lobby.game_state;
    Read(values, GBE_kDotaGenericLobbyMatchIdKey, match);
    Read(values, GBE_kDotaGenericLobbyStateKey, state);
    Read(values, GBE_kDotaGenericLobbyGameStateKey, game);

    // Guests may miss intermediate updates. A delayed pre-launch snapshot must
    // not rewind an active match or replace its endpoint with an empty one.
    if (lobby.match_id && (match != lobby.match_id || state < lobby.state ||
                           (state == lobby.state && game < lobby.game_state)))
        return false;
    lobby.match_id = match;
    lobby.state = state;
    lobby.game_state = game;
    uint64 server = lobby.server_id;
    Read(values, GBE_kDotaGenericLobbyServerIdKey, server);
    if (server || !match)
        lobby.server_id = server;
    if (const auto *raw = Find(values, GBE_kDotaGenericLobbyConnectKey)) {
        auto endpoint = GBE_NormalizeDotaPracticeLobbyConnect(*raw);
        if (!endpoint.empty() || !match)
            lobby.connect = std::move(endpoint);
    }
    Read(values, GBE_kDotaGenericLobbyGameStartTimeKey, lobby.game_start_time);
    return true;
}

const GBE_DotaLobbyMemberState *Lookup(const Members &members, uint64 id) {
    for (const auto &member : members)
        if (member.steam_id == id)
            return &member;
    return nullptr;
}

void SetOwner(DotaLobbyState &lobby, const GBE_DotaLobbyMemberState &owner) {
    lobby.owner_steam_id = owner.steam_id;
    lobby.owner_account_id = owner.account_id;
    lobby.owner_team = owner.team;
    lobby.owner_slot = owner.slot;
    lobby.owner_hero_id = owner.hero_id;
    lobby.owner_connected = owner.connected;
    lobby.owner_name = owner.name.empty() ? "Lobby Host" : owner.name;
}

std::string Persona(const Context &ctx, uint64 id, const std::string &published,
                    const std::string &owner_name, const std::string &previous) {
    if (id == ctx.local_id && !ctx.local_name.empty())
        return ctx.local_name;
    if (!published.empty())
        return published;
    if (!owner_name.empty() && owner_name != "Lobby Host")
        return owner_name;
    auto peer = ctx.friend_names.find(id);
    if (peer != ctx.friend_names.end())
        return peer->second;
    return previous.empty() ? owner_name : previous;
}

// The SO indexes refer to positions, including empty positions left by a kick
// or an owner transfer. Keep those positions across subsequent compact LAN lists.
// Only a new player may reuse a previously empty slot.
void PreserveSlots(Members &members, const Members &previous, bool transferred) {
    if (!transferred && std::none_of(previous.begin(), previous.end(),
                                     [](const auto &member) { return !member.steam_id; }))
        return;

    Members ordered(previous.size());
    size_t free_index = 0;
    for (auto &member : members) {
        const auto *old = Lookup(previous, member.steam_id);
        if (old) {
            ordered[old - previous.data()] = std::move(member);
            continue;
        }
        while (free_index < previous.size() && previous[free_index].steam_id)
            ++free_index;
        if (free_index < previous.size())
            ordered[free_index++] = std::move(member);
        else
            ordered.push_back(std::move(member));
    }
    members = std::move(ordered);
}

void MergeMembers(const Lobby &room, const Context &ctx, DotaLobbyState &lobby, SyncActions &actions) {
    const auto &values = room.values();
    const auto previous_owner = lobby.owner_steam_id;
    uint64 published_owner = 0;
    Read(values, GBE_kDotaGenericLobbyOwnerSteamIdKey, published_owner);
    uint64 owner = CSteamID((uint64)room.owner()).IsValid() ? room.owner() : published_owner;
    if (!owner)
        owner = previous_owner;

    const bool launched = lobby.lan && lobby.match_id && lobby.state >= 1;
    if (owner && owner == ctx.local_id && previous_owner && previous_owner != owner &&
        launched && lobby.state == 2 && !lobby.connect.empty()) {
        actions.suppressed_owner = true;
        owner = previous_owner;
    }
    const bool transferred = previous_owner && owner != previous_owner;
    actions.adopted_owner = transferred && owner == ctx.local_id;
    std::string owner_name = transferred ? std::string() : lobby.owner_name;
    if (!ctx.owns_lobby && owner == published_owner)
        Read(values, GBE_kDotaGenericLobbyOwnerNameKey, owner_name);

    Members members;
    members.reserve(room.members_size());
    for (const auto &source : room.members()) {
        const CSteamID id((uint64)source.id());
        if (!id.IsValid())
            continue;
        const uint64 sid = id.ConvertToUint64();
        const bool is_owner = sid == owner;
        const auto *old = Lookup(lobby.members, sid);
        GBE_DotaLobbyMemberState member{};
        if (old)
            member = *old;
        else {
            member.steam_id = sid;
            member.account_id = id.GetAccountID();
            member.team = is_owner ? GBE_kDotaTeamGoodGuys : GBE_kDotaTeamPlayerPool;
            member.slot = is_owner ? 1u : 0u;
        }
        if (is_owner && sid == previous_owner) {
            member.team = lobby.owner_team;
            member.slot = lobby.owner_slot;
            member.hero_id = lobby.owner_hero_id;
            member.connected = lobby.owner_connected;
        }

        const auto &data = source.values();
        std::string published;
        Read(data, GBE_kDotaGenericLobbyMemberNameKey, published);
        if (sid == ctx.local_id && published.empty() && !ctx.local_name.empty())
            actions.publish_member = true;
        member.name = Persona(ctx, sid, published, is_owner ? owner_name : "", member.name);

        // Before launch a player owns their slot. During play the host's 7034
        // roster wins over delayed member data from the lobby screen.
        const bool local = old && sid == ctx.local_id;
        const bool authoritative = ctx.owns_lobby && (is_owner || (launched && old));
        if (!local && !authoritative) {
            Read(data, GBE_kDotaGenericLobbyMemberTeamKey, member.team);
            Read(data, GBE_kDotaGenericLobbyMemberSlotKey, member.slot);
            uint32 hero = 0;
            Read(data, GBE_kDotaGenericLobbyMemberHeroKey, hero);
            if (hero)
                member.hero_id = hero;
            Read(data, GBE_kDotaGenericLobbyMemberConnectedKey, member.connected);
        }
        if (lobby.state == 3 && is_owner)
            member.connected = true;
        if (member.connected)
            member.leaver_status = 0;
        if (is_owner)
            SetOwner(lobby, member);
        GBE_UpsertDotaLobbyMember(members, member);
    }

    // An empty member list can occur between subscribing and joining. Keep
    // local data in that interval and disconnected peers during a LAN match.
    for (const auto &old : lobby.members) {
        if (!old.steam_id || Lookup(members, old.steam_id) || (transferred && old.steam_id == previous_owner))
            continue;
        if (room.members().empty() || old.steam_id == ctx.local_id || launched) {
            members.push_back(old);
            if (launched && !room.members().empty() && old.steam_id != owner)
                members.back().connected = false;
        }
    }
    if (room.members().empty() && owner && !Lookup(members, owner)) {
        GBE_DotaLobbyMemberState host{};
        host.steam_id = owner;
        host.account_id = CSteamID(owner).GetAccountID();
        host.team = GBE_kDotaTeamGoodGuys;
        host.slot = 1;
        host.name = Persona(ctx, owner, {}, owner_name, {});
        SetOwner(lobby, host);
        members.push_back(host);
    }
    PreserveSlots(members, lobby.members, transferred);
    lobby.members = std::move(members);
}

} // namespace

Fields EncodeRoom(const DotaLobbyState &lobby) {
    Fields fields{
        {GBE_kDotaGenericLobbyMarkerKey, GBE_kDotaGenericLobbyMarkerValue},
        {GBE_kDotaGenericLobbyDotaLobbyIdKey, Encode(lobby.lobby_id)},
        {GBE_kDotaGenericLobbyOwnerSteamIdKey, Encode(lobby.owner_steam_id)},
        {GBE_kDotaGenericLobbyOwnerAccountIdKey, Encode(lobby.owner_account_id)},
        {GBE_kDotaGenericLobbyOwnerNameKey, lobby.owner_name},
        {GBE_kDotaGenericLobbyStateKey, Encode(lobby.state)},
        {GBE_kDotaGenericLobbyGameStateKey, Encode(lobby.game_state)},
        {GBE_kDotaGenericLobbyMatchIdKey, Encode(lobby.match_id)},
        {GBE_kDotaGenericLobbyServerIdKey, Encode(lobby.match_id ? lobby.server_id : 0ull)},
        {GBE_kDotaGenericLobbyConnectKey, GBE_NormalizeDotaPracticeLobbyConnect(lobby.connect)},
        {GBE_kDotaGenericLobbyGameStartTimeKey, Encode(lobby.game_start_time)}
    };
    Settings([&](const char *key, auto field) { fields.emplace_back(key, Encode(lobby.*field)); });
    return fields;
}

Fields EncodeMember(const GBE_DotaLobbyMemberState &member) {
    return {{GBE_kDotaGenericLobbyMemberTeamKey, Encode(member.team)},
            {GBE_kDotaGenericLobbyMemberSlotKey, Encode(member.slot)},
            {GBE_kDotaGenericLobbyMemberHeroKey, Encode(member.hero_id)},
            {GBE_kDotaGenericLobbyMemberConnectedKey, Encode(member.connected)},
            {GBE_kDotaGenericLobbyMemberNameKey, member.name}};
}

bool IsPracticeRoom(const Lobby &room) {
    const auto *marker = Find(room.values(), GBE_kDotaGenericLobbyMarkerKey);
    return room.room_id() && !room.deleted() && marker && *marker == GBE_kDotaGenericLobbyMarkerValue;
}

uint64 PracticeLobbyId(const Lobby &room) {
    if (!IsPracticeRoom(room))
        return 0;
    uint64 id = 0;
    Read(room.values(), GBE_kDotaGenericLobbyDotaLobbyIdKey, id);
    return id;
}

bool Discover(const Lobby &room, const Context &context, DotaLobbyState &lobby) {
    const uint64 id = PracticeLobbyId(room);
    if (!id)
        return false;
    DotaLobbyState snapshot{};
    snapshot.lobby_id = id;
    snapshot.generic_lobby_id = room.room_id();
    snapshot.valid = snapshot.active = true;
    snapshot.lan = true;
    SyncActions actions;
    if (!Refresh(room, context, snapshot, actions))
        return false;
    lobby = std::move(snapshot);
    return true;
}

bool Refresh(const Lobby &room, const Context &context, DotaLobbyState &lobby, SyncActions &actions) {
    actions = {};
    if (!lobby.active || !lobby.lobby_id || lobby.generic_lobby_id != room.room_id() ||
        lobby.lobby_id != PracticeLobbyId(room))
        return false;

    if (!context.owns_lobby) {
        if (!ReadRuntime(room.values(), lobby))
            return false;
        Settings([&](const char *key, auto field) { Read(room.values(), key, lobby.*field); });
        if (lobby.room_name.empty())
            lobby.room_name = "Lobby";
    }
    MergeMembers(room, context, lobby, actions);
    return true;
}

Changes::Changes(const DotaLobbyState &a, const DotaLobbyState &b) {
    owner = a.owner_steam_id != b.owner_steam_id || a.owner_account_id != b.owner_account_id ||
            a.owner_name != b.owner_name || a.owner_team != b.owner_team || a.owner_slot != b.owner_slot ||
            a.owner_connected != b.owner_connected || a.owner_hero_id != b.owner_hero_id;
    settings = false;
    Settings([&](const char *, auto field) { settings |= a.*field != b.*field; });
    runtime = a.state != b.state || a.game_state != b.game_state ||
              a.match_id != b.match_id || a.server_id != b.server_id ||
              a.connect != b.connect || a.game_start_time != b.game_start_time;
    members = !GBE_DotaLobbyMembersEqual(a.members, b.members);
}

} // namespace gbe::dota::lan
