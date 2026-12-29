/* Protobuf-enabled integration tests for Dota 2 GC wire/SO builders, templates & packet recorder */

#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_wire_envelope.h"
#include "gc_common/gc_item_codec.h"
#include "dota2/dota_lobby_service.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
#include "dota2/dota_match_state.h"
#include "dota2/dota_lobby_kv.h"
#include "dota2/dota_so_proto_builders.h"
#include "dll/steam_game_coordinator.h"
#include <net.pb.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <dota/dota_gcmessages.pb.h>

#if defined(_WIN32) && !defined(__WINDOWS__)
#define __WINDOWS__ 1
#endif

// Minimal standalone link stubs so SO/proto builders run headlessly without initializing full Steam_Client.
std::string get_full_program_path() {
    return "./";
}

namespace {
struct CapturedGcPush {
    uint32 msg_type{};
    std::string body;
};
thread_local std::vector<CapturedGcPush> g_captured_gc_pushes;
} // namespace

void Steam_Game_Coordinator::push_incoming_immediate(uint32 msg_type, const std::string &message, std::function<void()>, std::function<void()>) {
    g_captured_gc_pushes.push_back(CapturedGcPush{msg_type, message});
}

void Steam_Game_Coordinator::push_incoming_delayed(uint32 msg_type, std::string message, double, std::function<void()>) {
    g_captured_gc_pushes.push_back(CapturedGcPush{msg_type, message});
}

std::string Steam_Game_Coordinator::serialize_item_to_gcprotobuf(const Econ_Item &item, CSteamID steam_id) {
    return gbe::gc::ItemCodec{steam_id, 570, 0, false, false}.ProtoItem(item, steam_id);
}

namespace {

int g_failures = 0;

#define CHECK_TRUE(expr) \
    do { \
        if (!(expr)) { \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures; \
        } \
    } while (0)

#define CHECK_EQ(a, b) \
    do { \
        const auto _va = (a); \
        const auto _vb = (b); \
        if (!(_va == _vb)) { \
            std::fprintf(stderr, "[FAIL] %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
            ++g_failures; \
        } \
    } while (0)

void TestPracticeRoomOperations() {
    using namespace gbe::dota;
    const lobby::Player host{76561198000000001ULL, 1, "Host"};
    const lobby::Player guest{76561198000000002ULL, 2, "Guest"};
    GBE_DotaPracticeLobbyCreateRequest create{};
    create.has_lobby_details = true;
    create.lobby_details.has_pass_key = create.has_pass_key = true;
    create.lobby_details.pass_key = "room";
    create.pass_key = "fallback";
    auto room = lobby::Create(101, host, create);
    CHECK_EQ(room.pass_key, "room");
    CHECK_EQ(lobby::CountPlayers(room), 1u);
    CHECK_TRUE(!lobby::ApplyDetails(room, create.lobby_details));
    room.generic_lobby_id = 102;
    GBE_DotaPracticeLobbyJoinRequest join{};
    join.has_lobby_id = true;
    join.lobby_id = room.lobby_id;
    DotaLobbyState local{};
    lobby::Join(local, guest, join, &room);
    CHECK_EQ(lobby::CountPlayers(local), 2u);
    local.match_id = 777;
    lobby::Join(local, guest, join, &room);
    CHECK_EQ(local.match_id, 777u);
    CHECK_EQ(local.members.size(), 2u);
    GBE_DotaPracticeLobbySetTeamSlotRequest edit{};
    edit.has_team = edit.has_slot = edit.has_bot_difficulty = true;
    edit.team = GBE_kDotaTeamBadGuys;
    edit.slot = 3;
    edit.bot_difficulty = 2;
    lobby::SetSlot(local, guest, edit);
    CHECK_EQ(local.owner_slot, 1u);
    CHECK_EQ(local.members.back().slot, 3u);
    CHECK_EQ(local.bot_difficulty_dire, 2u);
    CHECK_EQ(lobby::FindPlayer(local, guest.account_id), guest.steam_id);
    lobby::VacateSlot(local, guest.steam_id);
    CHECK_EQ(lobby::CountPlayers(local), 1u);
    CHECK_EQ(local.members.size(), 2u);
    CHECK_EQ(local.members.back().steam_id, 0u);
    CHECK_EQ(lobby::FindPlayer(local, guest.account_id), 0u);
}

void TestItemWireFormats() {
    const CSteamID user(76561198000000001ULL);
    Econ_Item item{};
    item.id = 123;
    item.def = 407;
    item.equip_states[2] = 3;
    item.attributes.push_back({6, 1.0f, "encoded"});
    const gbe::gc::ItemCodec tf2{user, 440, 20130319, false, true};
    const gbe::gc::ItemCodec dota{user, 570, 0, false, false};
    const gbe::gc::ItemCodec portal{user, 620, 20130319, true, true};
    gamecoordinator::tf2::CSOEconItem wire;
    CHECK_TRUE(wire.ParseFromString(tf2.ProtoItem(item, user)));
    CHECK_TRUE(wire.contains_equipped_state() && wire.contains_equipped_state_v2());
    CHECK_EQ(wire.attribute(0).value_bytes(), "encoded");
    CHECK_TRUE(wire.ParseFromString(dota.ProtoItem(item, user)));
    CHECK_TRUE(!wire.has_contains_equipped_state() && !wire.has_contains_equipped_state_v2());
    CHECK_EQ(wire.equipped_state_size(), 1);
    CHECK_TRUE(wire.ParseFromString(portal.ProtoItem(item, user)));
    CHECK_EQ(wire.attribute(0).value(), 0x3f800000u);
    CHECK_TRUE(!wire.attribute(0).has_value_bytes());
}

bool StripDirectGcHeader(const std::string &payload, uint32 expected_emsg, CMsgProtoBufHeader &out_hdr, std::string &out_body) {
    if (payload.size() < sizeof(ProtoBufMsgHeader_t))
        return false;
    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, payload.data(), sizeof(hdr));
    if (GBE_GC_MaskedEMsg(hdr.m_EMsgFlagged) != expected_emsg)
        return false;
    if (hdr.m_cubProtoBufExtHdr > payload.size() - sizeof(hdr))
        return false;
    out_hdr.Clear();
    if (hdr.m_cubProtoBufExtHdr > 0 &&
        !out_hdr.ParseFromArray(payload.data() + sizeof(hdr), static_cast<int>(hdr.m_cubProtoBufExtHdr))) {
        return false;
    }
    const size_t body_off = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    out_body.assign(payload.data() + body_off, payload.size() - body_off);
    return true;
}

void TestWrappedWelcomeHandshakeAndVariableWidthVersions() {
    constexpr uint64 kPlayerSteamId = 76561198085123456ULL;
    constexpr uint32 kPlayerAccountId = 124857728u;
    constexpr uint64 kSourceJobId = 0x1122334455667788ULL;

    // Test 1-byte (<128), 2-byte (6763), and 3-byte (>=16384) client version varints!
    for (uint32 client_version : {50u, 6763u, 20000u}) {
        CMsgProtoBufHeader inner_req_hdr;
        inner_req_hdr.set_client_steam_id(kPlayerSteamId);
        inner_req_hdr.set_job_id_source(kSourceJobId); // field 10 (fixed64)
        const std::string inner_hdr_bytes = inner_req_hdr.SerializeAsString();

        gamecoordinator::tf2::CMsgClientHello hello_body;
        hello_body.set_version(client_version);
        const std::string hello_body_bytes = hello_body.SerializeAsString();

        std::string inner_4006;
        gbe::gc::AppendFixed32LE(inner_4006, GBE_kEMsgGCClientHello | GBE_kProtoMask);
        gbe::gc::AppendFixed32LE(inner_4006, static_cast<uint32_t>(inner_hdr_bytes.size()));
        inner_4006.append(inner_hdr_bytes);
        inner_4006.append(hello_body_bytes);

        std::string outer_hdr;
        gbe::gc::AppendProtoFixed64(outer_hdr, 1u, kPlayerSteamId);
        gbe::gc::AppendProtoVarInt(outer_hdr, 2u, 0x2468ACEu);

        std::string outer_body;
        gbe::gc::AppendProtoVarInt(outer_body, 1u, GBE_kDotaAppId);
        gbe::gc::AppendProtoVarInt(outer_body, 2u, GBE_kEMsgGCClientHello | GBE_kProtoMask);
        gbe::gc::AppendProtoString(outer_body, 3u, inner_4006);

        std::string wrapped_5452;
        gbe::gc::AppendFixed32LE(wrapped_5452, GBE_kEMsgClientToGC | GBE_kProtoMask);
        gbe::gc::AppendFixed32LE(wrapped_5452, static_cast<uint32_t>(outer_hdr.size()));
        wrapped_5452.append(outer_hdr);
        wrapped_5452.append(outer_body);

        GBE_DotaHelloContext ctx{};
        CHECK_TRUE(GBE_ExtractDotaHelloContext(wrapped_5452.data(), static_cast<uint32>(wrapped_5452.size()), ctx));
        CHECK_TRUE(ctx.valid);
        CHECK_EQ(ctx.version, client_version);
        CHECK_TRUE(ctx.has_source_job);
        CHECK_EQ(ctx.source_job_id, kSourceJobId);

        std::string wrapped_welcome;
        CHECK_TRUE(GBE_BuildDotaClientWelcome(kPlayerSteamId, GBE_kDotaAppId, kPlayerAccountId, ctx, wrapped_welcome));

        std::string inner_4004;
        CHECK_TRUE(gbe::gc::ExtractWrappedClientFromGcPayload(wrapped_welcome, GBE_kEMsgGCClientWelcome, inner_4004));

        CMsgProtoBufHeader resp_hdr;
        std::string welcome_body_bytes;
        CHECK_TRUE(StripDirectGcHeader(inner_4004, GBE_kEMsgGCClientWelcome, resp_hdr, welcome_body_bytes));
        // Critical regression check: job_id_target MUST be field 11 fixed64 (0x59) parseable by CMsgProtoBufHeader!
        CHECK_TRUE(resp_hdr.has_job_id_target());
        CHECK_EQ(resp_hdr.job_id_target(), kSourceJobId);

        // Verify rewritten version and account-bound SO cache (owner_soid.id == kPlayerSteamId, 2002/2012 account_id)
        uint64 parsed_welcome_version = 0;
        const auto *wb = reinterpret_cast<const uint8 *>(welcome_body_bytes.data());
        CHECK_TRUE(GBE_ExtractProtoFieldUint64(
            wb, welcome_body_bytes.size(), GBE_FindProtoField(wb, welcome_body_bytes.size(), 1u), parsed_welcome_version));
        CHECK_EQ(parsed_welcome_version, static_cast<uint64>(client_version));

        std::string cache_raw;
        CHECK_TRUE(GBE_ExtractProtoFieldBytes(
            wb, welcome_body_bytes.size(), GBE_FindProtoField(wb, welcome_body_bytes.size(), 3u), cache_raw));
        gamecoordinator::tf2::CMsgSOCacheSubscribed cache;
        CHECK_TRUE(cache.ParseFromString(cache_raw));
        CHECK_TRUE(cache.has_owner_soid());
        CHECK_EQ(cache.owner_soid().id(), kPlayerSteamId);
    }
}

void TestConnectedPlayers7034RepeatedAndSignedLead() {
    constexpr uint64 kP1 = 76561198000000001ULL;
    constexpr uint64 kP2 = 76561198000000002ULL;
    constexpr uint64 kP3 = 76561198000000003ULL;
    constexpr uint64 kP4 = 76561198000000004ULL;

    gamecoordinator::dota::CMsgConnectedPlayers req;
    req.set_game_state(5u);
    req.set_send_reason(2u);
    req.set_first_blood_happened(true);
    req.set_radiant_kills(8u);
    req.set_dire_kills(14u);
    req.set_radiant_lead(-4250); // Negative signed int32 lead when Dire leads!
    req.set_building_state(0x1234u);

    auto add_cp = [&](uint64 sid, uint32 hero) {
        auto *p = req.add_connected_players();
        p->set_steam_id(sid);
        p->set_hero_id(hero);
    };
    add_cp(kP1, 1u);
    add_cp(kP2, 74u);
    add_cp(kP3, 138u);

    auto *dp = req.add_disconnected_players();
    dp->set_steam_id(kP4);
    dp->mutable_leaver_state()->set_lobby_state(2u);
    dp->mutable_leaver_state()->set_game_state(5u);

    auto add_draft = [&](uint64 sid, uint32 team, uint32 slot0) {
        auto *d = req.add_drafts();
        d->set_steam_id(sid);
        d->set_player_team(team);
        d->set_team_slot(slot0);
    };
    add_draft(kP1, 0u, 0u);
    add_draft(kP2, 0u, 1u);
    add_draft(kP3, 1u, 0u);

    const std::string req_bytes = req.SerializeAsString();
    const GBE_Dota7034RequestShape shape = GBE_ParseDota7034RequestShape(
        reinterpret_cast<const uint8 *>(req_bytes.data()), req_bytes.size());

    CHECK_TRUE(shape.has_radiant_lead);
    CHECK_EQ(shape.radiant_lead, -4250);
    CHECK_EQ(shape.connected_players.size(), static_cast<size_t>(3));
    CHECK_EQ(shape.connected_players[2].steam_id, kP3);
    CHECK_EQ(shape.connected_players[2].hero_id, 138u);
    CHECK_EQ(shape.disconnected_players.size(), static_cast<size_t>(1));
    CHECK_EQ(shape.disconnected_players[0].steam_id, kP4);
    CHECK_EQ(shape.drafts.size(), static_cast<size_t>(3));

    // The first update for a newcomer already carries a draft and a hero.
    gbe::dota::DotaLobbyState roster{};
    roster.owner_steam_id = kP1;
    roster.members.resize(2);
    roster.members[0].steam_id = kP1;
    roster.members[0].leaver_status = 1;
    roster.members[1].steam_id = kP4;
    roster.members[1].connected = true;
    CHECK_TRUE(gbe::dota::match::UpdateRoster(roster, shape, kP1));
    CHECK_TRUE(roster.owner_connected);
    CHECK_EQ(roster.owner_slot, 1u);
    CHECK_EQ(roster.owner_hero_id, 1u);
    CHECK_EQ(roster.members[0].leaver_status, 0u);
    CHECK_TRUE(!roster.members[1].connected);
    CHECK_EQ(roster.members.size(), 4u);
    if (roster.members.size() == 4) {
        CHECK_EQ(roster.members[2].steam_id, kP2);
        CHECK_EQ(roster.members[2].slot, 2u);
        CHECK_EQ(roster.members[2].hero_id, 74u);
        CHECK_EQ(roster.members[3].team, 1u);
        CHECK_EQ(roster.members[3].hero_id, 138u);
    }
    CHECK_TRUE(!gbe::dota::match::UpdateRoster(roster, shape, kP1));

    std::vector<GBE_DotaLobbyMemberState> members(4);
    members[0].steam_id = kP1; members[0].team = 0u; members[0].slot = 1u; members[0].hero_id = 1u; members[0].connected = true;
    members[1].steam_id = kP2; members[1].team = 0u; members[1].slot = 2u; members[1].hero_id = 74u; members[1].connected = true;
    members[2].steam_id = kP3; members[2].team = 1u; members[2].slot = 1u; members[2].hero_id = 138u; members[2].connected = true;
    members[3].steam_id = kP4; members[3].team = 1u; members[3].slot = 2u; members[3].hero_id = 44u; members[3].connected = false;

    std::string resp_payload;
    CHECK_TRUE(GBE_BuildDota7034ConnectedPlayersResponsePayload(
        kP1, 2u, 5u, 0u, 1u, members, shape, true, 0x77ULL, resp_payload));

    CMsgProtoBufHeader resp_hdr;
    std::string resp_body;
    CHECK_TRUE(StripDirectGcHeader(resp_payload, 7034u, resp_hdr, resp_body));
    CHECK_EQ(resp_hdr.job_id_target(), 0x77ULL);

    gamecoordinator::dota::CMsgConnectedPlayers parsed_resp;
    CHECK_TRUE(parsed_resp.ParseFromString(resp_body));
    CHECK_EQ(parsed_resp.connected_players_size(), 3);
    CHECK_EQ(parsed_resp.disconnected_players_size(), 1);
    CHECK_EQ(parsed_resp.drafts_size(), 3);
    CHECK_EQ(parsed_resp.radiant_lead(), -4250);
}

void TestLanLobbySnapshots() {
    using namespace gbe::dota;
    constexpr uint64 host = 76561198000000001ULL;
    constexpr uint64 guest = host + 1;
    constexpr uint64 peer = host + 2;
    DotaLobbyState source{};
    source.active = source.valid = source.lan = true;
    source.lobby_id = 29999999999999999ULL;
    source.generic_lobby_id = 109775241000000123ULL;
    source.owner_steam_id = host;
    source.owner_account_id = CSteamID(host).GetAccountID();
    source.owner_name = "Host";
    source.room_name = "Room";
    source.pass_key = "room-key";
    source.lan_host_ping_location = "ping";
    source.allow_cheats = source.allow_spectating = source.fill_with_bots = true;
    source.game_mode = 1;
    source.server_region = 15;
    source.visibility = 2;
    source.bot_difficulty_radiant = 3;
    source.bot_difficulty_dire = 4;
    source.bot_radiant = UINT64_MAX;
    source.bot_dire = 1ull << 40;
    source.tv_port = 27020;
    source.tv_secret_code = 1ull << 50;
    source.owner_team = 1;
    source.owner_slot = 3;
    source.owner_hero_id = 74;
    source.owner_connected = true;

    Lobby room;
    room.set_room_id(source.generic_lobby_id);
    room.set_owner(host);
    for (const auto &[key, value] : lan::EncodeRoom(source))
        (*room.mutable_values())[key] = value;
    auto add = [&](uint64 id, const char *name, uint32 team, uint32 slot, uint32 hero) {
        auto *member = room.add_members();
        member->set_id(id);
        source.members.push_back({id, CSteamID(id).GetAccountID(), team, slot, hero, true, 0, name});
        for (const auto &[key, value] : lan::EncodeMember(source.members.back()))
            (*member->mutable_values())[key] = value;
    };
    add(host, "Host", 1, 3, 74);
    add(guest, "Guest", 0, 2, 88);
    add(peer, "Peer", GBE_kDotaTeamPlayerPool, 0, 0);

    // Cross a real protobuf boundary and use the same data for discovery and refresh.
    const auto wire = room.SerializeAsString();
    CHECK_TRUE(room.ParseFromString(wire));
    lan::Context ctx{guest, "Guest", false, {}};
    DotaLobbyState lobby{};
    CHECK_TRUE(lan::Discover(room, ctx, lobby));
    CHECK_EQ(lobby.lobby_id, source.lobby_id);
    CHECK_TRUE(!lan::Changes(source, lobby).any());
    lan::SyncActions actions;
    CHECK_TRUE(lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(!lan::Changes(source, lobby).any());
    CHECK_TRUE(!actions.publish_member && !actions.adopted_owner && !actions.suppressed_owner);

    // Missing, empty, invalid, zero and case-insensitive keys have distinct semantics.
    auto &values = *room.mutable_values();
    values.erase(GBE_kDotaGenericLobbyPassKeyKey);
    values[GBE_kDotaGenericLobbyServerRegionKey] = "4294967296";
    values[GBE_kDotaGenericLobbyGameModeKey] = "3x";
    values[GBE_kDotaGenericLobbyBotRadiantKey] = "-1";
    CHECK_TRUE(lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(!lan::Changes(source, lobby).any());
    values[GBE_kDotaGenericLobbyPassKeyKey] = "";
    values[GBE_kDotaGenericLobbyLanPingKey] = "";
    values[GBE_kDotaGenericLobbyTvPortKey] = "0";
    values[GBE_kDotaGenericLobbyTvSecretCodeKey] = "0";
    values.erase(GBE_kDotaGenericLobbyLanKey);
    values["GBE_DOTA_LAN"] = "0";
    CHECK_TRUE(lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(lan::Changes(source, lobby).settings);
    CHECK_TRUE(lobby.pass_key.empty() && lobby.lan_host_ping_location.empty() && !lobby.lan);
    CHECK_TRUE(!lobby.tv_port && !lobby.tv_secret_code);

    // A guest can jump directly to selection. Delayed setup data cannot rewind it.
    Lobby running = room;
    auto &runtime = *running.mutable_values();
    runtime["GBE_DOTA_LAN"] = "1";
    runtime[GBE_kDotaGenericLobbyStateKey] = "2";
    runtime[GBE_kDotaGenericLobbyGameStateKey] = "2";
    runtime[GBE_kDotaGenericLobbyMatchIdKey] = "1234567890123";
    runtime[GBE_kDotaGenericLobbyServerIdKey] = "456";
    runtime[GBE_kDotaGenericLobbyConnectKey] = " 192.168.1.8:27015 extra ";
    runtime[GBE_kDotaGenericLobbyGameStartTimeKey] = "123";
    CHECK_TRUE(lan::Refresh(running, ctx, lobby, actions));
    CHECK_TRUE(lobby.state == 2 && lobby.game_state == 2 && lobby.game_start_time == 123);
    CHECK_TRUE(lobby.match_id == 1234567890123ULL && lobby.server_id == 456);
    CHECK_EQ(lobby.connect, "192.168.1.8:27015");
    auto played = lobby;
    CHECK_TRUE(!lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(!lan::Changes(played, lobby).any());

    // On the host an old slot, hero or connection flag cannot undo server decisions.
    lan::Context owner{host, "Host", true, {}};
    auto &player = played.members.at(1);
    player.connected = false;
    player.leaver_status = 1;
    player.hero_id = 32;
    player.team = 1;
    player.slot = 5;
    const auto confirmed = played;
    CHECK_TRUE(lan::Refresh(running, owner, played, actions));
    CHECK_TRUE(!lan::Changes(confirmed, played).any());

    // A generic lobby owner change during signon is not a host migration.
    running.set_owner(guest);
    running.mutable_members()->DeleteSubrange(0, 1);
    CHECK_TRUE(lan::Refresh(running, ctx, played, actions));
    CHECK_TRUE(actions.suppressed_owner && !actions.adopted_owner);
    CHECK_EQ(played.owner_steam_id, host);

    // Before launch the new owner keeps their slot, even on a second refresh.
    lobby = source;
    room.set_owner(guest);
    room.mutable_members()->DeleteSubrange(0, 1);
    CHECK_TRUE(lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(actions.adopted_owner && !actions.suppressed_owner);
    CHECK_TRUE(lobby.owner_steam_id == guest && lobby.owner_team == 0 && lobby.owner_slot == 2);
    CHECK_EQ(lobby.owner_name, "Guest");
    CHECK_EQ(lobby.members.size(), 3u);
    CHECK_TRUE(!lobby.members.at(0).steam_id && lobby.members.at(1).steam_id == guest);
    const auto transferred = lobby;
    ctx.owns_lobby = true;
    CHECK_TRUE(lan::Refresh(room, ctx, lobby, actions));
    CHECK_TRUE(!actions.adopted_owner && !lan::Changes(transferred, lobby).any());

    // A kick leaves an empty slot, even if it's the last slot. Reuse it on join.
    auto kicked = transferred;
    kicked.members.back() = {};
    room.mutable_members()->RemoveLast();
    CHECK_TRUE(lan::Refresh(room, ctx, kicked, actions));
    CHECK_TRUE(kicked.members.size() == 3 && !kicked.members.back().steam_id);
    room.add_members()->set_id(peer);
    CHECK_TRUE(lan::Refresh(room, ctx, kicked, actions));
    CHECK_TRUE(kicked.members.size() == 3 && kicked.members.front().steam_id == peer);
    CHECK_TRUE(kicked.members.at(1).steam_id == guest && !kicked.members.at(2).steam_id);

    room.set_room_id(source.generic_lobby_id + 1);
    CHECK_TRUE(!lan::Refresh(room, ctx, lobby, actions));
    room.set_room_id(source.generic_lobby_id);
    values[GBE_kDotaGenericLobbyDotaLobbyIdKey] = "42";
    CHECK_TRUE(!lan::Refresh(room, ctx, lobby, actions));
    values.erase(GBE_kDotaGenericLobbyMarkerKey);
    CHECK_TRUE(!lan::Discover(room, ctx, lobby));
    room.set_deleted(true);
    CHECK_TRUE(!lan::Discover(room, ctx, lobby));
}

void TestMatchProgression() {
    using namespace gbe::dota;
    using namespace gbe::dota::match;
    DotaLobbyState lobby{};
    lobby.active = true;
    lobby.lobby_id = 11;
    lobby.owner_steam_id = 22;
    lobby.lan = true;
    lobby.game_mode = 1;
    CHECK_TRUE(CanLaunch(lobby));
    lobby.match_id = 33;
    lobby.game_start_time = 123;
    BeginSetup(lobby);
    CHECK_TRUE(!CanLaunch(lobby));
    CHECK_TRUE(!ApplyStep(lobby, Step::Run, 22));
    lobby.connect = "192.168.1.10:27015";
    BeginSetup(lobby);
    CHECK_EQ(lobby.launch_phase, GBE_kDotaLaunchPhaseSetupSynced);
    Progression progression;
    const auto start = Progression::Clock::time_point{};
    GBE_Dota7034RequestShape poll{};
    poll.has_game_state = true;
    poll.game_state = 3;
    auto plan = [&] { return progression.OnPlayers(lobby, poll, 22, 1, start); };
    CHECK_TRUE(plan().empty()); // Waiting for 4511.
    lobby.launch_4511_seen = true;
    CHECK_TRUE((plan() == std::vector<Step>{Step::Run, Step::WaitForPlayers}));
    for (auto step : plan())
        CHECK_TRUE(ApplyStep(lobby, step, 22));
    CHECK_EQ(lobby.game_state, 1u);
    CHECK_TRUE(!ApplyStep(lobby, Step::StrategyTime, 22));
    lobby.members.emplace_back().steam_id = 44;
    CHECK_TRUE((plan() == std::vector<Step>{Step::WaitForPlayers}));
    CHECK_TRUE(!ApplyStep(lobby, Step::HeroSelection, 22));
    lobby.members[0].connected = true;
    CHECK_TRUE((plan() == std::vector<Step>{Step::WaitForPlayers, Step::HeroSelection, Step::StrategyTime}));
    CHECK_TRUE(ApplyStep(lobby, Step::HeroSelection, 22));

    poll.game_state = 2;
    poll.has_send_reason = true;
    poll.send_reason = 2;
    CHECK_TRUE(plan().empty());
    const auto early = start + std::chrono::milliseconds(999);
    const auto due = start + std::chrono::seconds(1);
    CHECK_TRUE(!progression.TakeStrategyFallback(lobby, 1, early));
    progression.OnPlayers(lobby, poll, 22, 1, early);
    CHECK_TRUE(progression.TakeStrategyFallback(lobby, 1, due)); // A second poll doesn't extend it.
    CHECK_TRUE(!progression.TakeStrategyFallback(lobby, 1, due));
    plan();
    CHECK_TRUE(!progression.TakeStrategyFallback(lobby, 2, due)); // Session changed.
    plan();
    poll.send_reason = 10;
    CHECK_TRUE((plan() == std::vector<Step>{Step::StrategyTime}));
    CHECK_TRUE(!progression.TakeStrategyFallback(lobby, 1, due)); // Explicit transition cancels timer.
    lobby.members[0].connected = false;
    CHECK_TRUE(!ApplyStep(lobby, Step::StrategyTime, 22));
    lobby.members[0].connected = true;
    CHECK_TRUE(ApplyStep(lobby, Step::StrategyTime, 22));
    CHECK_TRUE(!ApplyStep(lobby, Step::HeroSelection, 22));
    BeginSignout(lobby);
    CHECK_EQ(lobby.state, 2u);
    CHECK_EQ(lobby.game_state, 6u);
    EnterPostGame(lobby);
    CHECK_TRUE(!CanLaunch(lobby));
    CHECK_TRUE(plan().empty());
    for (auto step : {Step::Run, Step::WaitForPlayers, Step::HeroSelection, Step::StrategyTime})
        CHECK_TRUE(!ApplyStep(lobby, step, 22));
}

void TestPracticeLobbySoBuildersInGameAndMemberEquality() {
    // 1. GBE_DotaLobbyMembersEqual must detect leaver_status transitions (e.g. DISCONNECTED=1 -> ABANDONED=5)!
    GBE_DotaLobbyMemberState m1{};
    m1.steam_id = 76561198000000001ULL;
    m1.account_id = 40000001u;
    m1.leaver_status = 1u;
    GBE_DotaLobbyMemberState m2 = m1;
    CHECK_TRUE(GBE_DotaLobbyMembersEqual({m1}, {m2}));
    m2.leaver_status = 5u;
    CHECK_TRUE(!GBE_DotaLobbyMembersEqual({m1}, {m2}));

    // 2. In-game (state=2, game_state=4) with extra_startup_account_id=0 and owner_connected=false:
    //    - object_2016 MUST still include Battle Pass event_points (field 3) for owner_account_id
    //    - object_2004 MUST mark disconnected owner with leaver_status=1 (field 16) and preserve broadcast channel (field 58)
    gbe::dota::DotaLobbyState lobby{};
    lobby.valid = true;
    lobby.active = true;
    lobby.lobby_id = GBE_GenerateDotaLobbyId();
    lobby.owner_steam_id = 76561198000000001ULL;
    lobby.owner_account_id = CSteamID(static_cast<uint64>(lobby.owner_steam_id)).GetAccountID();
    lobby.owner_name = "HostPlayer";
    lobby.owner_team = 0u;
    lobby.owner_slot = 1u;
    lobby.owner_hero_id = 74u;
    lobby.owner_connected = false; // Host temporarily disconnected in-game!
    lobby.state = 2u;
    lobby.game_state = 4u;
    lobby.match_id = GBE_GenerateDotaMatchId();
    lobby.server_id = 0x01400001C0A8010AULL;
    lobby.connect = "192.168.1.10:27015";
    lobby.room_name = "LAN Test";
    lobby.game_mode = 1u;
    lobby.lan = true;
    lobby.has_broadcast_channel = true;
    lobby.broadcast_channel_id = 2u;
    lobby.broadcast_description = "Caster";

    GBE_DotaLobbyMemberState host_m{};
    host_m.steam_id = lobby.owner_steam_id;
    host_m.account_id = lobby.owner_account_id;
    host_m.team = 0u;
    host_m.slot = 1u;
    host_m.hero_id = 74u;
    host_m.connected = false;
    host_m.name = "HostPlayer";

    GBE_DotaLobbyMemberState guest_m{};
    guest_m.steam_id = 76561198000000002ULL;
    guest_m.account_id = CSteamID(static_cast<uint64>(guest_m.steam_id)).GetAccountID();
    guest_m.team = 1u;
    guest_m.slot = 1u;
    guest_m.hero_id = 1u;
    guest_m.connected = true;
    guest_m.name = "GuestPlayer";
    lobby.members = {host_m, {}, guest_m}; // A kick left the middle slot vacant.

    std::string obj_2015, obj_2016, obj_2004, obj_2014;
    GBE_BuildDotaPracticeLobbySOObjectData(
        lobby, "HostPlayer", /*extra_startup_account_id=*/0u, obj_2015, obj_2016, obj_2004, obj_2014);

    // Verify object_2016 has field 3 (event_points) populated despite extra_startup_account_id == 0!
    const auto *b2016 = reinterpret_cast<const uint8 *>(obj_2016.data());
    CHECK_TRUE(GBE_FindProtoField(b2016, obj_2016.size(), 3u).found);

    // Verify object_2004 has broadcast_channel (field 58) and owner member (field 120) has field 16 == 1 (DISCONNECTED)
    const auto *b2004 = reinterpret_cast<const uint8 *>(obj_2004.data());
    CHECK_TRUE(GBE_FindProtoField(b2004, obj_2004.size(), 58u).found);
    uint32 vacant = 0;
    CHECK_TRUE(GBE_ExtractProtoFieldUint32(
        b2004, obj_2004.size(), GBE_FindProtoField(b2004, obj_2004.size(), 123u), vacant));
    CHECK_EQ(vacant, 1u);

    // Both SO arrays must keep the same indices. A single NUL is an invalid protobuf tag.
    auto check_slots = [&](const uint8 *data, size_t size, uint32 field) {
        for (uint64 expected : {host_m.steam_id, uint64{0}, guest_m.steam_id}) {
            const auto slot = GBE_FindProtoField(data, size, field);
            CHECK_TRUE(slot.found && slot.wire_type == 2u);
            if (!slot.found)
                return;
            const auto *member = data + slot.value_offset;
            if (expected == 0) {
                CHECK_EQ(slot.value_size, 0u);
            } else {
                uint64 id = 0;
                CHECK_TRUE(GBE_ExtractProtoFieldUint64(
                    member, slot.value_size, GBE_FindProtoField(member, slot.value_size, 1u), id));
                CHECK_EQ(id, expected);
            }
            const size_t consumed = slot.value_offset + slot.value_size;
            data += consumed;
            size -= consumed;
        }
        CHECK_TRUE(!GBE_FindProtoField(data, size, field).found);
    };
    check_slots(b2004, obj_2004.size(), 120u);
    check_slots(b2016, obj_2016.size(), 1u);

    std::string first_member_2004;
    CHECK_TRUE(GBE_ExtractProtoFieldBytes(
        b2004, obj_2004.size(), GBE_FindProtoField(b2004, obj_2004.size(), 120u), first_member_2004));
    uint32 owner_leaver = 0;
    CHECK_TRUE(GBE_ExtractProtoFieldUint32(
        reinterpret_cast<const uint8 *>(first_member_2004.data()),
        first_member_2004.size(),
        GBE_FindProtoField(reinterpret_cast<const uint8 *>(first_member_2004.data()), first_member_2004.size(), 16u),
        owner_leaver));
    CHECK_EQ(owner_leaver, 1u);

    // Verify GBE_BuildDotaPracticeLobbyDetailsUpdatePayload builds valid CMsgSOMultipleObjects in one pass
    std::string msg_26;
    CHECK_TRUE(GBE_BuildDotaPracticeLobbyDetailsUpdatePayload(lobby, "HostPlayer", msg_26));
    CMsgProtoBufHeader hdr_26;
    std::string body_26;
    CHECK_TRUE(StripDirectGcHeader(msg_26, GBE_kDotaPracticeLobbyDetailsUpdate, hdr_26, body_26));
    gamecoordinator::tf2::CMsgSOMultipleObjects so_26;
    CHECK_TRUE(so_26.ParseFromString(body_26));
    CHECK_TRUE(so_26.has_owner_soid());
    CHECK_EQ(so_26.owner_soid().type(), 3u);
    CHECK_EQ(so_26.owner_soid().id(), lobby.lobby_id);
    CHECK_EQ(so_26.objects_size(), 5);
}

void TestLaunchCacheTemplateUnwrapOrderAndEconItemAccountPatch() {
    // 1. GBE_GenerateDotaLobbyId invariants + GBE_ParseUint64OrZero hardening
    for (int i = 0; i < 32; ++i) {
        const uint64 lid = GBE_GenerateDotaLobbyId();
        CHECK_EQ(std::to_string(lid).size(), static_cast<size_t>(17));
        std::vector<uint8> enc;
        CHECK_TRUE(GBE_EncodeVarUint64WithExpectedSize(lid, 8u, enc));
    }
    CHECK_EQ(GBE_ParseUint64OrZero("-1"), 0ULL);
    CHECK_EQ(GBE_ParseUint64OrZero("99999999999999999999999999999"), 0ULL);
    CHECK_EQ(GBE_ParseUint64OrZero("18446744073709551615"), UINT64_MAX);

    // 2. Wrapped launch CacheSubscribed template replay must unwrap 5453 BEFORE patching identifiers
    //    and preserve multi-member lobby state.
    constexpr uint64 kOwnerSteamId = 76561198098765432ULL;
    const uint32 kOwnerAccountId = CSteamID(static_cast<uint64>(kOwnerSteamId)).GetAccountID();

    gbe::dota::DotaLobbyState lobby{};
    lobby.valid = true;
    lobby.active = true;
    lobby.lobby_id = GBE_GenerateDotaLobbyId();
    lobby.owner_steam_id = kOwnerSteamId;
    lobby.owner_account_id = kOwnerAccountId;
    lobby.owner_name = "Alice";
    lobby.owner_connected = true;
    lobby.state = 2u;
    lobby.game_state = 2u;
    lobby.match_id = GBE_GenerateDotaMatchId();
    lobby.server_id = 0x01400001AC100001ULL;
    lobby.connect = "172.16.0.1:27015";
    lobby.game_start_time = 1710000000u;
    lobby.lan = true;

    GBE_DotaLobbyMemberState m_host{};
    m_host.steam_id = kOwnerSteamId;
    m_host.account_id = kOwnerAccountId;
    m_host.connected = true;
    m_host.name = "Alice";
    GBE_DotaLobbyMemberState m_guest{};
    m_guest.steam_id = 76561198011111111ULL;
    m_guest.account_id = CSteamID(static_cast<uint64>(m_guest.steam_id)).GetAccountID();
    m_guest.connected = true;
    m_guest.name = "Bob";
    lobby.members = {m_host, m_guest};

    std::string replay_24;
    CHECK_TRUE(GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(
        lobby, "Alice", kOwnerAccountId, replay_24));
    CMsgProtoBufHeader hdr_24;
    std::string body_24;
    CHECK_TRUE(StripDirectGcHeader(replay_24, GBE_kDotaCacheSubscribed, hdr_24, body_24));
    gamecoordinator::tf2::CMsgSOCacheSubscribed cache_24;
    CHECK_TRUE(cache_24.ParseFromString(body_24));
    CHECK_EQ(cache_24.owner_soid().type(), 3u);
    CHECK_EQ(cache_24.owner_soid().id(), lobby.lobby_id);

    // 3. Login GBE_kDotaCacheSubscribedTemplate (emsg=24) must patch CSOEconItem (type_id=1) account_id (field 2)!
    std::string login_24;
    CHECK_TRUE(GBE_BuildDotaDirectReplayMessage(
        GBE_kDotaCacheSubscribedTemplate,
        sizeof(GBE_kDotaCacheSubscribedTemplate),
        kOwnerAccountId,
        kOwnerSteamId,
        /*replace_account=*/true,
        /*replace_steam_id=*/true,
        /*has_target_job=*/false,
        0ULL,
        24u,
        24u,
        0u,
        "test_login_24",
        login_24));

    CMsgProtoBufHeader login_hdr;
    std::string login_body;
    CHECK_TRUE(StripDirectGcHeader(login_24, GBE_kDotaCacheSubscribed, login_hdr, login_body));
    gamecoordinator::tf2::CMsgSOCacheSubscribed login_cache;
    CHECK_TRUE(login_cache.ParseFromString(login_body));

    int checked_econ_items = 0;
    for (int i = 0; i < login_cache.objects_size(); ++i) {
        const auto &sub = login_cache.objects(i);
        if (sub.type_id() != 1)
            continue;
        for (int j = 0; j < sub.object_data_size(); ++j) {
            gamecoordinator::tf2::CSOEconItem econ_item;
            CHECK_TRUE(econ_item.ParseFromString(sub.object_data(j)));
            CHECK_EQ(econ_item.account_id(), kOwnerAccountId);
            ++checked_econ_items;
        }
    }
    CHECK_TRUE(checked_econ_items > 10);
}

void TestPacketRecorderAppIdIsolationWithProtobuf() {
#ifdef __WINDOWS__
    const char *log_path = "test_gbe_proto_recorder_tmp.log";
    _putenv_s("GBE_LOG_PATH", log_path);
    _putenv_s("GBE_LOG", "debug");
#else
    const char *log_path = "/tmp/test_gbe_proto_recorder_tmp.log";
    std::remove(log_path);
    setenv("GBE_LOG_PATH", log_path, 1);
    setenv("GBE_LOG", "debug", 1);
#endif
    gbe::diag::ResetForTesting();
    gbe::diag::SetPacketRecorderEnabled(true);

    gamecoordinator::dota::CMsgClientToGCEquipItems equip_msg;
    auto *eq = equip_msg.add_equips();
    eq->set_item_id(0x4000123400000001ULL);
    eq->set_new_class(74u);
    eq->set_new_slot(2u);
    const std::string equip_body = equip_msg.SerializeAsString();

    // App 570 -> must decode CMsgClientToGCEquipItems (new_class: 74)
    gbe::diag::RecordGcPacket(
        gbe::diag::PacketDir::SendToGc, false, nullptr,
        570u, 2569u | GBE_kProtoMask, false, false, 0ULL,
        equip_body.data(), equip_body.size());

    // App 440 (TF2) with same EMsg 2569 -> must NOT fall through into Dota 2 schema!
    gbe::diag::RecordGcPacket(
        gbe::diag::PacketDir::SendToGc, false, nullptr,
        440u, 2569u | GBE_kProtoMask, false, false, 0ULL,
        equip_body.data(), equip_body.size());

    gbe::diag::SetPacketRecorderEnabled(false);
    gbe::diag::Flush();

    std::ifstream in(log_path);
    const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    CHECK_TRUE(content.find("app=570 emsg=2569(k_EMsgClientToGCEquipItems)") != std::string::npos);
    CHECK_TRUE(content.find("new_class: 74") != std::string::npos);
    CHECK_TRUE(content.find("app=440 emsg=2569(UNKNOWN_EMSG)") != std::string::npos);

    std::remove(log_path);
#ifdef __WINDOWS__
    _putenv_s("GBE_LOG_PATH", "");
    _putenv_s("GBE_LOG", "");
#else
    unsetenv("GBE_LOG_PATH");
    unsetenv("GBE_LOG");
#endif
    gbe::diag::ResetForTesting();
}

} // namespace

int main() {
    TestPracticeRoomOperations();
    TestItemWireFormats();
    TestWrappedWelcomeHandshakeAndVariableWidthVersions();
    TestConnectedPlayers7034RepeatedAndSignedLead();
    TestLanLobbySnapshots();
    TestMatchProgression();
    TestPracticeLobbySoBuildersInGameAndMemberEquality();
    TestLaunchCacheTemplateUnwrapOrderAndEconItemAccountPatch();
    TestPacketRecorderAppIdIsolationWithProtobuf();

    if (g_failures == 0) {
        std::printf("[PASS] All test_gc_proto suites passed (0 failures).\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_gc_proto finished with %d failure(s).\n", g_failures);
    return 1;
}
