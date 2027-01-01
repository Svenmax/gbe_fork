#define STEAM_API_FUNCTIONS_IMPL
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "gc_csgo/csgo_config.h"
#include "gc_csgo/csgo_gc_coordinator.h"
#include "gc_csgo/csgo_inventory.h"
#include "gc_csgo/csgo_inventory_messages.h"
#include "gc_csgo/csgo_item_schema.h"
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_lobby_kv.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <thread>
#include <csgo/csgo_gcmessages.pb.h>
#include <dota/dota_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>

namespace {
using namespace gbe::gc;
using namespace gbe::dota;
using GC = Steam_Game_Coordinator;

#define REQUIRE(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "GC integration failure at line %d: %s\n", __LINE__, #expr); \
    std::exit(EXIT_FAILURE); \
} } while (false)

void send_request(GC &gc, uint32 emsg, bool wrapped, const std::string &body = {}) {
    std::string packet;
    if (emsg == 7038) {
        AppendFixed32LE(packet, emsg | kProtoMask);
        AppendFixed32LE(packet, 9);
        AppendProtoFixed64(packet, 10, 123);
        packet += body;
    } else {
        REQUIRE(BuildInnerGcProtoPayload(emsg, false, 0, body, packet));
    }
    if (wrapped) {
        std::string outer;
        AppendProtoVarInt(outer, 1, get_steam_client()->settings_client->get_local_game_id().AppID());
        AppendProtoVarInt(outer, 2, emsg | kProtoMask);
        AppendProtoString(outer, 3, packet);
        packet.clear();
        AppendFixed32LE(packet, kEMsgClientToGC | kProtoMask);
        AppendFixed32LE(packet, 2);
        AppendProtoVarInt(packet, 2, 1);
        packet += outer;
        emsg = kEMsgClientToGC;
    }
    REQUIRE(gc.SendMessage_(emsg | kProtoMask, packet.data(), packet.size()) == k_EGCResultOK);
}

uint32 receive(GC &gc, bool wrapped, std::string *frame = nullptr) {
    uint32 size = 0, type = 0;
    REQUIRE(gc.IsMessageAvailable(&size));
    std::string bytes(size, '\0');
    REQUIRE(gc.RetrieveMessage(&type, bytes.data(), size, &size) == k_EGCResultOK);
    REQUIRE((MaskEMsg(type) == kEMsgClientFromGC) == wrapped);
    if (wrapped) {
        std::string inner;
        REQUIRE(ExtractWrappedClientFromGcPayload(bytes, 0, inner));
        REQUIRE(inner.size() >= sizeof(type));
        std::memcpy(&type, inner.data(), sizeof(type));
        bytes = std::move(inner);
    }
    if (frame)
        *frame = std::move(bytes);
    return MaskEMsg(type);
}

#include "csgo_integration.h"

void test_delivery(GC &gc) {
    int ready = 0, delivered = 0;
    uint32 type = 0, size = 0;
    gc.push_incoming_immediate(3001 | kProtoMask, "payload", [&] { ++ready; }, [&] {
        ++delivered;
        REQUIRE(!gc.has_queued_incoming_emsg(3001));
        gc.push_incoming_immediate(3003, "next");
    });
    gc.push_incoming_immediate(3002, "discard", {}, [&] { REQUIRE(false); });
    REQUIRE(ready == 1 && delivered == 0);
    REQUIRE(gc.peek_front_incoming_message(&type, &size) && type == 3001 && size == 7);
    char short_buffer{};
    REQUIRE(gc.RetrieveMessage(&type, &short_buffer, 1, &size) == k_EGCResultBufferTooSmall);
    REQUIRE(delivered == 0 && gc.message_queue_counts().second == 2);
    const auto removed = gc.discard_queued_messages_if([](uint32 id) { return id == 3002; });
    REQUIRE(removed.first == 0 && removed.second == 1);
    std::string bytes;
    REQUIRE(receive(gc, false, &bytes) == 3001 && bytes == "payload");
    REQUIRE(delivered == 1 && receive(gc, false, &bytes) == 3003 && bytes == "next");
    REQUIRE(gc.RetrieveMessage(&type, &short_buffer, 1, &size) == k_EGCResultNoMessage && size == 0);
}

void test_other_profiles(Steam_Client &sc, uint32 app) {
    auto &client = *sc.steam_game_coordinator;
    auto &server = *sc.steam_gameserver_game_coordinator;
    server.initialize_gc();
    REQUIRE(client.is_gc_initialized() && server.is_gc_initialized());
    if (app == 730 || app == 4465480) {
        test_csgo::run(sc, app);
        return;
    }

    REQUIRE(app == 440);
    const bool legacy = std::getenv("GC_TEST_LEGACY") != nullptr;
    auto wait_for = [&](GC &gc) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        uint32 size = 0;
        while (!gc.IsMessageAvailable(&size)) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            sc.RunCallbacks(true, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    wait_for(client);
    REQUIRE(receive(client, false) == 4004 && client.has_welcome_received());
    wait_for(server);
    REQUIRE(receive(server, false) == 4005 && server.has_welcome_received());
    wait_for(client);
    uint32 size = 0, type = 0;
    REQUIRE(client.IsMessageAvailable(&size));
    std::string payload(size, '\0');
    REQUIRE(client.RetrieveMessage(&type, payload.data(), size, &size) == k_EGCResultOK);
    REQUIRE(type == (legacy ? 24u : (24u | kProtoMask)));
    const auto owner = sc.settings_client->get_local_steam_id().ConvertToUint64();
    if (legacy) {
        // v1 header, two nil job IDs, owner, type count, type ID, item count.
        std::string expected(18, '\xff');
        expected[0] = 1;
        expected[1] = 0;
        expected.append(reinterpret_cast<const char *>(&owner), sizeof(owner));
        expected.append("\x01\0\x01\0\0\0\0\0", 8);
        REQUIRE(payload == expected);
    } else {
        GcDecodedPacket packet;
        REQUIRE(DecodeDirectGcPacket(app, owner, type, payload.data(), size, packet));
        gamecoordinator::tf2::CMsgSOCacheSubscribed cache;
        REQUIRE(cache.ParseFromString(packet.body) && cache.owner() == owner);
        REQUIRE(cache.objects_size() == 1 && cache.objects(0).type_id() == 1);
    }
    // The same local item must survive mapping to network IDs and back.
    auto &item = client.mutable_items().emplace_back();
    const uint64 account = sc.settings_client->get_local_steam_id().GetAccountID();
    const uint64 id = sc.settings_client->use_32bit_inventory_item_ids
        ? (7ull << 20) | (account & 0xfffffu) : (7ull << 32) | account;
    item.id = item.original_id = id;
    item.def = 407;
    item.quantity = 1;
    item.equip_states[2] = 3;
    std::string change(18, '\0');
    change.append(reinterpret_cast<const char *>(&id), sizeof(id));
    const uint32 position = 31;
    change.append(reinterpret_cast<const char *>(&position), sizeof(position));
    REQUIRE(client.SendMessage_(1001, change.data(), change.size()) == k_EGCResultOK);
    wait_for(client);
    REQUIRE(receive(client, false) == 22);
    client.shutdown_gc();
    client.initialize_gc();
    const auto &saved = client.get_items();
    REQUIRE(saved.size() == 1 && saved.front().id == id && saved.front().original_id == id);
    REQUIRE(saved.front().inv_pos == position && saved.front().equip_states.at(2) == 3);
    REQUIRE(client.delete_item(id, true));
    REQUIRE(client.get_items().empty());
    std::printf("[PASS] TF2 %s welcome and inventory\n", legacy ? "legacy" : "protobuf");
}

void start_match(GC &client, GC &server) {
    client.clear_message_queues();
    server.clear_message_queues();
    auto &hub = GetDotaSessionHub();
    hub.ResetAllForTests();
    DotaLobbyState lobby{};
    lobby.active = true;
    lobby.lobby_id = 29999999999999999ULL;
    lobby.match_id = 8781757536ULL;
    lobby.owner_steam_id = get_steam_client()->settings_client->get_local_steam_id().ConvertToUint64();
    lobby.owner_name = "Host";
    lobby.server_id = get_steam_client()->settings_server->get_local_steam_id().ConvertToUint64();
    lobby.connect = "192.168.1.10:27015";
    lobby.owner_connected = true;
    lobby.game_mode = 1;
    lobby.state = 2;
    lobby.game_state = 2;
    lobby.has_chat_channel = true;
    lobby.chat_channel_id = 1234;
    hub.PublishSharedLobby(lobby, "test", true);
}

void expect_lobby_update(GC &gc, bool wrapped, uint32 state, uint32 game_state) {
    std::string frame;
    REQUIRE(receive(gc, wrapped, &frame) == 26);
    GcDecodedPacket packet;
    REQUIRE(DecodeDirectGcPacket(570, 0, 26 | kProtoMask, frame.data(), frame.size(), packet));
    gamecoordinator::tf2::CMsgSOMultipleObjects update;
    REQUIRE(update.ParseFromString(packet.body));
    for (const auto &object : update.objects()) {
        if (object.type_id() != 2004)
            continue;
        const auto *data = reinterpret_cast<const uint8 *>(object.object_data().data());
        const auto size = object.object_data().size();
        uint32 actual_state = 0, actual_game = 0;
        REQUIRE(GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 4), actual_state));
        GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 22), actual_game);
        REQUIRE(actual_state == state);
        REQUIRE(actual_game == game_state);
        return;
    }
    REQUIRE(false);
}

std::pair<uint64, uint64> test_launch(GC &client, GC &server, bool wrapped) {
    auto &hub = GetDotaSessionHub();
    gamecoordinator::dota::CMsgPracticeLobbyCreate create;
    create.mutable_lobby_details()->set_game_name("New room");
    create.mutable_lobby_details()->set_fill_with_bots(false);
    send_request(client, 7038, wrapped, create.SerializeAsString());
    REQUIRE(receive(client, wrapped) == 24);
    REQUIRE(receive(client, wrapped) == 7055);
    const auto created = hub.SnapshotLobby();
    REQUIRE(created.room_name == "New room" && !created.fill_with_bots);
    gamecoordinator::dota::CMsgPracticeLobbySetDetails edit;
    edit.set_lobby_id(created.lobby_id + 1);
    edit.set_game_name("Edited");
    edit.set_visibility(2);
    const auto previous = hub.lobby_revision();
    send_request(client, 7046, wrapped, edit.SerializeAsString());
    REQUIRE(hub.lobby_revision() == previous && client.message_queue_counts().second == 0);
    edit.set_lobby_id(created.lobby_id);
    for (int attempt = 0; attempt < 2; ++attempt) {
        send_request(client, 7046, wrapped, edit.SerializeAsString());
        expect_lobby_update(client, wrapped, 0, 0);
        REQUIRE(hub.lobby_revision() == previous + 1);
        REQUIRE(hub.SnapshotLobby().room_name == "Edited" && !hub.SnapshotLobby().fill_with_bots);
    }

    send_request(client, 7041, wrapped);
    expect_lobby_update(client, wrapped, 1, 0);
    const auto setup = hub.SnapshotLobby();
    REQUIRE(setup.match_id && setup.state == 1 && setup.game_state == 0);
    send_request(client, 7041, wrapped);
    REQUIRE(hub.SnapshotLobby().match_id == setup.match_id);
    REQUIRE(client.message_queue_counts().second == 0);

    // These are published by the server GC through the host client's matchmaking store.
    const CSteamID owner(setup.owner_steam_id);
    auto check_owner = [&](bool expected) {
        Lobby room;
        REQUIRE(get_steam_client()->steam_matchmaking->GetLobbySnapshot(CSteamID(setup.generic_lobby_id), room));
        DotaLobbyState guest_view;
        REQUIRE(lan::Discover(room, {}, guest_view));
        REQUIRE(guest_view.owner_steam_id == setup.owner_steam_id);
        REQUIRE(guest_view.owner_connected == expected);
        REQUIRE(guest_view.members.size() == 1 && guest_view.members.front().connected == expected);
    };
    REQUIRE(server.dota_coordinator()->OnClientConnected(owner, true));
    check_owner(true);
    REQUIRE(server.dota_coordinator()->OnClientDisconnected(owner));
    check_owner(false);
    REQUIRE(server.dota_coordinator()->OnClientConnected(owner, true));
    check_owner(true);

    std::string available;
    AppendProtoVarInt(available, 1, setup.lobby_id);
    send_request(server, 4511, false, available);
    std::string poll;
    AppendProtoVarInt(poll, 2, 3);
    send_request(server, 7034, false, poll);
    expect_lobby_update(server, false, 2, 0);
    expect_lobby_update(server, false, 2, 1);
    expect_lobby_update(server, false, 2, 1);
    REQUIRE(receive(server, false) == 7034);
    REQUIRE(hub.SnapshotLobby().game_state == 1);
    REQUIRE(client.message_queue_counts().second == 0); // LAN owner signon.
    send_request(server, 7034, false, poll);
    for (uint32 phase : {1u, 2u, 3u, 3u})
        expect_lobby_update(server, false, 2, phase);
    REQUIRE(receive(server, false) == 7034);
    REQUIRE(hub.SnapshotLobby().game_state == 3);
    for (uint32 phase : {2u, 3u}) {
        REQUIRE(receive(client, false) == 24);
        expect_lobby_update(client, false, 2, phase);
    }
    REQUIRE(client.message_queue_counts().second == 0);
    const auto revision = hub.lobby_revision();
    send_request(server, 7034, false, poll);
    expect_lobby_update(server, false, 2, 3);
    REQUIRE(receive(server, false) == 7034);
    REQUIRE(hub.lobby_revision() == revision);
    send_request(server, 4506, false); // A late setup event cannot rewind the match.
    REQUIRE(hub.SnapshotLobby().game_state == 3);
    REQUIRE(server.message_queue_counts().second == 0);
    send_request(server, 7004, false);
    while (server.message_queue_counts().second)
        receive(server, false);
    REQUIRE(!hub.SnapshotLobby().active);
    REQUIRE(receive(client, false) == 25);
    std::string leave;
    AppendProtoVarInt(leave, 1, hub.GetPostGameChannel().chat_channel_id);
    send_request(client, 7272, wrapped, leave);
    REQUIRE(receive(client, wrapped) == 7014);
    REQUIRE(!hub.GetPostGameChannel().active);
    const std::pair<size_t, size_t> empty{};
    REQUIRE(client.message_queue_counts() == empty);
    REQUIRE(server.message_queue_counts() == empty);
    REQUIRE(get_steam_client()->settings_client->get_lobby() == k_steamIDNil);
    REQUIRE(get_steam_client()->steam_matchmaking->GetLobbyListSnapshot().empty());
    return {setup.lobby_id, setup.match_id};
}

void test_guest_join(GC &client) {
    // Simulate the host publishing a room and the guest seeing it before the
    // JoinLobby acknowledgement. Only this isolated matchmaking store changes
    // identity. The real client GC stays logged in as the guest throughout.
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    auto *sc = get_steam_client();
    auto &hub = GetDotaSessionHub();
    hub.ResetAllForTests();
    client.clear_message_queues();
    const auto previous_lobby = sc->settings_client->get_lobby();
    auto *previous_mm = sc->steam_matchmaking;
    Settings actor = *sc->settings_client;
    const auto guest = actor.get_local_steam_id();
    CSteamID host(guest.GetAccountID() + 1, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeIndividual);
    Settings remote(host, actor.get_local_game_id(), "Host", "english", true);
    Steam_Matchmaking mm(&actor, sc->local_storage, sc->network, sc->callback_results_client,
                         sc->callbacks_client, sc->run_every_runcb);
    sc->steam_matchmaking = &mm;
    std::swap(actor, remote);
    const auto id = mm.CreateLobbyImmediate(k_ELobbyTypeInvisible, 10);
    constexpr uint64 lobby_id = 29999999999999993ULL;
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyMarkerKey, GBE_kDotaGenericLobbyMarkerValue));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyDotaLobbyIdKey, std::to_string(lobby_id).c_str()));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyRoomNameKey, "Original"));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyPassKeyKey, "sample"));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyAllowCheatsKey, "1"));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyFillWithBotsKey, "1"));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyVisibilityKey, "2"));
    REQUIRE(mm.SetLobbyData(id, GBE_kDotaGenericLobbyTvPortKey, "27020"));
    mm.SetLobbyMemberData(id, GBE_kDotaGenericLobbyMemberNameKey, "Host");
    mm.SetLobbyMemberData(id, GBE_kDotaGenericLobbyMemberTeamKey, "1");
    mm.SetLobbyMemberData(id, GBE_kDotaGenericLobbyMemberSlotKey, "4");
    mm.SetLobbyMemberData(id, GBE_kDotaGenericLobbyMemberHeroKey, "74");
    std::swap(actor, remote);

    Common_Message invite;
    invite.set_source_id(host.ConvertToUint64());
    invite.mutable_friend_messages()->set_type(Friend_Messages::LOBBY_INVITE);
    invite.mutable_friend_messages()->set_lobby_id(id.ConvertToUint64());
    auto *dota = client.dota_coordinator();
    REQUIRE(dota->HandleFriendMessage(&invite));
    std::string frame;
    REQUIRE(receive(client, false, &frame) == 24);
    REQUIRE(GBE_IsDotaLobbyInviteCacheSubscribedPayload(frame));
    REQUIRE(!hub.SnapshotLobby().active);

    std::string join;
    AppendProtoVarInt(join, 1, lobby_id);
    send_request(client, 7044, false, join);
    REQUIRE(receive(client, false) == 7113);
    REQUIRE(!hub.SnapshotLobby().active);
    AppendProtoString(join, 3, "sample");
    send_request(client, 7044, false, join);
    REQUIRE(receive(client, false, &frame) == 24);
    REQUIRE(receive(client, false) == 7113);
    const auto joined = hub.SnapshotLobby();
    REQUIRE(joined.lobby_id == lobby_id && joined.owner_steam_id == host.ConvertToUint64());
    REQUIRE(joined.owner_team == 1 && joined.owner_slot == 4 && joined.owner_hero_id == 74);
    REQUIRE(joined.members.size() == 2 && joined.members.back().steam_id == guest.ConvertToUint64());
    REQUIRE(joined.members.back().team == GBE_kDotaTeamPlayerPool && !joined.members.back().slot);
    REQUIRE(joined.allow_cheats && joined.fill_with_bots && joined.visibility == 2 && joined.tv_port == 27020);

    GcDecodedPacket packet;
    REQUIRE(DecodeDirectGcPacket(570, 0, 24 | kProtoMask, frame.data(), frame.size(), packet));
    gamecoordinator::tf2::CMsgSOCacheSubscribed cache;
    REQUIRE(cache.ParseFromString(packet.body));
    REQUIRE(cache.objects_size() > 0 && cache.objects(0).type_id() == 2004);
    REQUIRE(cache.objects(0).object_data_size() == 1);
    const auto &data = cache.objects(0).object_data(0);
    const auto *bytes = reinterpret_cast<const uint8 *>(data.data());
    auto field = [&](uint32 tag) {
        uint32 value = 0;
        REQUIRE(GBE_ExtractProtoFieldUint32(bytes, data.size(), GBE_FindProtoField(bytes, data.size(), tag), value));
        return value;
    };
    REQUIRE(field(13) == 1 && field(14) == 1 && field(75) == 2);

    const auto revision = hub.lobby_revision();
    dota->OnRunCallbacks();
    REQUIRE(hub.lobby_revision() == revision);
    REQUIRE(client.message_queue_counts().second == 0);
    const Steam_Matchmaking::Metadata edits{
        {GBE_kDotaGenericLobbyRoomNameKey, "Updated"},
        {GBE_kDotaGenericLobbyPassKeyKey, ""},
        {GBE_kDotaGenericLobbyTvPortKey, "0"}};
    const Steam_Matchmaking::Metadata slot{
        {GBE_kDotaGenericLobbyMemberTeamKey, "0"},
        {GBE_kDotaGenericLobbyMemberSlotKey, "2"}};
    REQUIRE(!mm.UpdateLobbyDataBatch(id, edits, slot)); // Guest cannot edit room data.
    std::swap(actor, remote);
    REQUIRE(mm.UpdateLobbyDataBatch(id, edits, slot));
    REQUIRE(!mm.UpdateLobbyDataBatch(id, edits, slot)); // No new broadcast.
    std::swap(actor, remote);
    dota->OnRunCallbacks();
    expect_lobby_update(client, false, 0, 0);
    const auto refreshed = hub.SnapshotLobby();
    REQUIRE(refreshed.room_name == "Updated" && refreshed.pass_key.empty() && !refreshed.tv_port);
    REQUIRE(refreshed.owner_team == 0 && refreshed.owner_slot == 2);
    REQUIRE(refreshed.members.front().team == 0 && refreshed.members.front().slot == 2);
    dota->OnRunCallbacks();
    REQUIRE(hub.lobby_revision() == revision + 1);
    REQUIRE(client.message_queue_counts().second == 0);

    std::string chat;
    AppendProtoString(chat, 2, "Lobby");
    AppendProtoVarInt(chat, 4, 3);
    send_request(client, 7009, true, chat);
    REQUIRE(receive(client, true, &frame) == 7010);
    REQUIRE(DecodeDirectGcPacket(570, 0, 7010 | kProtoMask, frame.data(), frame.size(), packet));
    gamecoordinator::dota::CMsgDOTAJoinChatChannelResponse channel;
    REQUIRE(channel.ParseFromString(packet.body));
    REQUIRE(channel.members_size() == 2);
    REQUIRE(channel.members(0).steam_id() == guest.ConvertToUint64());
    REQUIRE(channel.members(1).steam_id() == host.ConvertToUint64());
    REQUIRE(channel.members(1).persona_name() == "Host");
    sc->steam_matchmaking = previous_mm;
    sc->settings_client->set_lobby(previous_lobby);
    hub.ResetAllForTests();
}

void test_roster_commits(GC &client, GC &server) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    std::string poll;
    for (uint64 id = 76561198000000001ULL; id <= 76561198000000010ULL; ++id) {
        std::string player;
        AppendProtoFixed64(player, 1, id);
        AppendProtoVarInt(player, 2, 74);
        AppendProtoString(poll, 1, player);
    }
    const auto before = hub.lobby_revision();
    send_request(server, 7034, false, poll);
    REQUIRE(hub.SnapshotLobby().members.size() == 10);
    REQUIRE(hub.lobby_revision() == before + 1);
    send_request(server, 7034, false, poll);
    REQUIRE(hub.lobby_revision() == before + 1);
}

void test_reconnect(GC &client, GC &server) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    const auto owner = hub.SnapshotLobby().owner_steam_id;
    hub.MutateLobby("seed owner", true, nullptr, [&](auto &lobby) {
        auto &member = lobby.members.emplace_back();
        member.steam_id = owner;
        member.connected = true;
        member.hero_id = lobby.owner_hero_id = 74;
    });
    auto *dota = server.dota_coordinator();
    REQUIRE(dota->OnClientDisconnected(CSteamID(owner)));
    const auto disconnected = hub.SnapshotLobby();
    REQUIRE(!disconnected.owner_connected && !disconnected.members.front().connected);
    const auto rev = hub.lobby_revision();
    REQUIRE(dota->OnClientDisconnected(CSteamID(owner)));
    REQUIRE(hub.lobby_revision() == rev);
    REQUIRE(dota->OnClientConnected(CSteamID(owner), true));
    const auto rejoined = hub.SnapshotLobby();
    REQUIRE(rejoined.owner_connected && rejoined.members.front().connected);
    REQUIRE(rejoined.owner_hero_id == 74 && rejoined.members.front().hero_id == 74);
    REQUIRE(hub.lobby_revision() == rev + 1);
}

void test_signout(GC &client, GC &server, bool wrapped) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    std::string inventory;
    REQUIRE(GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(1, hub.SnapshotLobby().owner_steam_id, inventory));
    client.push_incoming_immediate(25 | kProtoMask, inventory);
    server.push_incoming_immediate(25 | kProtoMask, inventory);
    send_request(server, 7004, wrapped);
    REQUIRE(hub.SnapshotLobby().abandon_postgame_active);
    REQUIRE(receive(client, false) == 25);
    REQUIRE(receive(server, false) == 25);
    REQUIRE(hub.SnapshotLobby().active);
    bool got_response = false;
    while (server.message_queue_counts().second > 1) {
        if (receive(server, wrapped) == 7005)
            got_response = true;
    }
    REQUIRE(got_response);
    uint32 type = 0, size = 0;
    char byte{};
    REQUIRE(server.RetrieveMessage(&type, &byte, 1, &size) == k_EGCResultBufferTooSmall);
    REQUIRE(hub.SnapshotLobby().active);
    REQUIRE(receive(server, wrapped) == 25);
    REQUIRE(!hub.SnapshotLobby().active);
    const auto postgame = hub.GetPostGameChannel();
    REQUIRE(postgame.active);
    REQUIRE(receive(client, false) == 25); // Server notifies the local client after retrieval.
    std::string leave;
    AppendProtoVarInt(leave, 1, postgame.chat_channel_id);
    send_request(client, 7272, wrapped, leave);
    REQUIRE(receive(client, wrapped) == 7014);
    REQUIRE(!hub.GetPostGameChannel().active);
}

void test_abandon(GC &client, GC &server, bool wrapped) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    send_request(client, 7035, wrapped);
    REQUIRE(hub.SnapshotLobby().abandon_postgame_active);
    while (client.message_queue_counts().second)
        receive(client, wrapped);
    std::string leave;
    AppendProtoVarInt(leave, 1, 5678);
    send_request(client, 7272, wrapped, leave);
    leave.clear();
    AppendProtoVarInt(leave, 1, 1234);
    send_request(client, 7272, wrapped, leave);
    REQUIRE(hub.SnapshotLobby().active);
    REQUIRE(receive(client, wrapped) == 7014); // Unrelated channel.
    REQUIRE(hub.SnapshotLobby().active);
    REQUIRE(receive(client, wrapped) == 7014);
    REQUIRE(!hub.SnapshotLobby().active);
}

void test_restart(GC &client, GC &server, bool wrapped) {
    start_match(client, server);
    client.shutdown_gc();
    client.initialize_gc();
    REQUIRE(client.message_queue_counts().second == 0);
    std::string hello;
    AppendProtoVarInt(hello, 1, 100);
    send_request(client, 4006, wrapped, hello);
    REQUIRE(receive(client, wrapped) == 4004);
    REQUIRE(receive(client, wrapped) == 24);
}

void test_disconnect(GC &client, GC &server, bool wrapped) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    hub.MutateLobby("signon", true, nullptr, [](auto &lobby) { lobby.game_state = 0; });
    const uint64 remote = 76561198000000001ULL;
    auto *dota = server.dota_coordinator();
    dota->OnInventoryResponseReceived(remote, {}, false);
    REQUIRE(server.message_queue_counts().second == 0);
    dota->OnInventoryResponseReceived(remote, {}, true);
    REQUIRE(server.message_queue_counts().first == 2);
    send_request(server, 7035, wrapped);
    REQUIRE(receive(server, false) == 25); // Remote equipment, not the pending disconnect.
    REQUIRE(hub.SnapshotLobby().active);
    REQUIRE(receive(server, wrapped) == 25);
    REQUIRE(!hub.SnapshotLobby().active);
}

void test_discard_on_shutdown(GC &client, GC &server) {
    start_match(client, server);
    send_request(server, 7004, false);
    auto &hub = GetDotaSessionHub();
    REQUIRE(hub.SnapshotLobby().abandon_postgame_active);
    server.shutdown_gc();
    server.initialize_gc();
    REQUIRE(server.message_queue_counts().second == 0);
    std::string unsub;
    REQUIRE(GBE_BuildDotaLobbyCacheUnsubscribedPayload(hub.SnapshotLobby().lobby_id, unsub));
    server.push_incoming_immediate(25 | kProtoMask, unsub);
    REQUIRE(receive(server, false) == 25);
    REQUIRE(hub.SnapshotLobby().active);
}

void test_stale_work(GC &client, GC &server) {
    // Control the fallback tick explicitly while the SDK background worker is live.
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    auto original = hub.SnapshotLobby();
    send_request(server, 7004, true);
    hub.ResetSharedLobby("new session");
    hub.PublishSharedLobby(original, "reuse IDs", true);
    while (server.message_queue_counts().second)
        receive(server, true);
    REQUIRE(hub.SnapshotLobby().active);

    std::string poll;
    AppendProtoVarInt(poll, 2, 2);
    AppendProtoVarInt(poll, 8, 2);
    for (bool reset : {true, false}) {
        send_request(server, 7034, false, poll);
        send_request(server, 7034, false, poll);
        if (reset) {
            hub.ResetSharedLobby("cancel fallback");
            hub.PublishSharedLobby(original, "reuse IDs", true);
        }
        server.clear_message_queues();
        std::this_thread::sleep_for(std::chrono::milliseconds(1050));
        server.dota_coordinator()->OnRunCallbacks();
        REQUIRE(hub.SnapshotLobby().game_state == (reset ? 2u : 3u));
        REQUIRE(server.message_queue_counts().second == (reset ? 0u : 1u));
    }
}

void expect_kick_update(GC &gc, uint64 host_id, uint64 lobby_id) {
    std::string frame;
    REQUIRE(receive(gc, false, &frame) == 26);
    GcDecodedPacket packet;
    REQUIRE(DecodeDirectGcPacket(570, 0, 26 | kProtoMask, frame.data(), frame.size(), packet));
    gamecoordinator::tf2::CMsgSOMultipleObjects update;
    REQUIRE(update.ParseFromString(packet.body) && update.owner_soid().id() == lobby_id);
    for (const auto &object : update.objects()) {
        if (object.type_id() != 2004)
            continue;
        const auto *data = reinterpret_cast<const uint8 *>(object.object_data().data());
        const auto size = object.object_data().size();
        auto expect_index = [&](uint32 tag, uint32 expected) {
            const auto field = GBE_FindProtoField(data, size, tag);
            uint32 index = 0;
            REQUIRE(GBE_ExtractProtoFieldUint32(data, size, field, index) && index == expected);
            const size_t end = field.value_offset + field.value_size;
            REQUIRE(!GBE_FindProtoField(data + end, size - end, tag).found);
        };
        expect_index(121, 0); // Only the host is active.
        expect_index(123, 1); // Keep the guest's original index as a free slot.
        const auto owner = GBE_FindProtoField(data, size, 120);
        REQUIRE(owner.found && owner.wire_type == 2);
        const auto *member = data + owner.value_offset;
        uint64 id = 0;
        REQUIRE(GBE_ExtractProtoFieldUint64(member, owner.value_size,
                GBE_FindProtoField(member, owner.value_size, 1), id) && id == host_id);
        const size_t next = owner.value_offset + owner.value_size;
        const auto vacant = GBE_FindProtoField(data + next, size - next, 120);
        REQUIRE(vacant.found && vacant.wire_type == 2 && vacant.value_size == 0);
        return;
    }
    REQUIRE(false);
}

// Each peer has its own Steam client, storage, sockets and session hub. Advance
// only after observing the peer's change through the real matchmaking transport.
void test_lan_peer(Steam_Client &sc, bool host) {
    using namespace std::chrono;
    auto &gc = *sc.steam_game_coordinator;
    auto &mm = *sc.steam_matchmaking;
    auto &hub = GetDotaSessionHub();
    const auto self = sc.settings_client->get_local_steam_id().ConvertToUint64();
    REQUIRE(!sc.settings_client->disable_networking);
    auto wait_for = [&](const char *event, auto condition, uint32 keep_from = 0) {
        const auto deadline = steady_clock::now() + seconds(15);
        do {
            sc.RunCallbacks(true, false);
            uint32 type = 0;
            while (gc.peek_front_incoming_message(&type, nullptr) && type != keep_from)
                receive(gc, false);
            if (condition(hub.SnapshotLobby()))
                return;
            std::this_thread::sleep_for(milliseconds(10));
        } while (steady_clock::now() < deadline);
        const auto room = hub.SnapshotLobby();
        std::fprintf(stderr, "%s timed out waiting for %s (room=%s owner=%llu members=%zu visible=%zu)\n",
            host ? "host" : "guest", event, room.room_name.c_str(),
            static_cast<unsigned long long>(room.owner_steam_id), room.members.size(), mm.GetLobbyListSnapshot().size());
        std::exit(EXIT_FAILURE);
    };
    auto join = [&](uint64 id) {
        std::string request;
        AppendProtoVarInt(request, 1, id);
        send_request(gc, 7044, false, request);
        REQUIRE(receive(gc, false) == 24);
        REQUIRE(receive(gc, false) == 7113);
        REQUIRE(hub.SnapshotLobby().lobby_id == id);
    };
    auto join_chat = [&] {
        gamecoordinator::dota::CMsgDOTAJoinChatChannel chat;
        chat.set_channel_name("Lobby_" + std::to_string(hub.SnapshotLobby().lobby_id));
        chat.set_channel_type(3);
        send_request(gc, 7009, false, chat.SerializeAsString());
        REQUIRE(receive(gc, false) == 7010);
        REQUIRE(hub.SnapshotLobby().has_chat_channel);
    };
    auto rename = [&](const char *name) {
        gamecoordinator::dota::CMsgPracticeLobbySetDetails edit;
        edit.set_lobby_id(hub.SnapshotLobby().lobby_id);
        edit.set_game_name(name);
        send_request(gc, 7046, false, edit.SerializeAsString());
        expect_lobby_update(gc, false, 0, 0);
    };
    auto select_slot = [&](uint32 slot) {
        gamecoordinator::dota::CMsgPracticeLobbySetTeamSlot edit;
        edit.set_team(GBE_kDotaTeamBadGuys);
        edit.set_slot(slot);
        send_request(gc, 7047, false, edit.SerializeAsString());
        expect_lobby_update(gc, false, 0, 0);
    };
    // An empty SO slot survives a transfer to keep surviving member indices stable.
    auto alone = [&](const DotaLobbyState &room) {
        return room.owner_steam_id == self && mm.GetNumLobbyMembers(CSteamID(room.generic_lobby_id)) == 1 &&
            std::count_if(room.members.begin(), room.members.end(), [](const auto &m) { return m.steam_id != 0; }) == 1;
    };
    auto peer_in_slot = [&](const DotaLobbyState &room, uint32 slot) {
        for (const auto &m : room.members)
            if (m.steam_id != self && m.team == GBE_kDotaTeamBadGuys && m.slot == slot)
                return room.members.size() == 2;
        return false;
    };
    auto leave = [&] {
        send_request(gc, 7040, false);
        REQUIRE(receive(gc, false) == 25);
        REQUIRE(!hub.SnapshotLobby().active);
    };
    if (host) {
        gamecoordinator::dota::CMsgPracticeLobbyCreate create;
        create.mutable_lobby_details()->set_game_name("Initial");
        send_request(gc, 7038, false, create.SerializeAsString());
        REQUIRE(receive(gc, false) == 24);
        REQUIRE(receive(gc, false) == 7055);
        const auto initial = hub.SnapshotLobby();
        wait_for("guest slot", [&](const auto &s) { return peer_in_slot(s, 2); });
        rename("Updated");
        wait_for("guest confirmation", [&](const auto &s) { return peer_in_slot(s, 3); });
        join_chat();
        const auto before = hub.SnapshotLobby();
        REQUIRE(before.members.size() == 2 && before.members.front().steam_id == self);
        gamecoordinator::dota::CMsgPracticeLobbyKick kick;
        kick.set_account_id(before.members.back().account_id);
        send_request(gc, 7081, false, kick.SerializeAsString());
        expect_kick_update(gc, self, initial.lobby_id);
        REQUIRE(alone(hub.SnapshotLobby()));
        wait_for("kicked guest rejoining", [&](const auto &s) { return peer_in_slot(s, 5); });
        REQUIRE(hub.SnapshotLobby().members.back().steam_id == before.members.back().steam_id);
        leave();
        wait_for("new owner's publication", [&](const auto &) {
            Lobby room;
            DotaLobbyState view;
            return mm.GetLobbySnapshot(CSteamID(initial.generic_lobby_id), room) &&
                lan::Discover(room, {}, view) && view.lobby_id == initial.lobby_id &&
                view.owner_steam_id != self && view.room_name == "Transferred";
        });
        join(initial.lobby_id);
        REQUIRE(hub.SnapshotLobby().owner_steam_id != self);
        select_slot(4);
        wait_for("rejoin confirmation", [](const auto &s) { return s.room_name == "Rejoined"; });
        leave();
    } else {
        DotaLobbyState found;
        wait_for("discovery", [&](const auto &) {
            for (auto id : mm.GetLobbyListSnapshot()) {
                Lobby room;
                if (mm.GetLobbySnapshot(id, room) && lan::Discover(room, {}, found) && found.room_name == "Initial")
                    return true;
            }
            return false;
        });
        join(found.lobby_id);
        select_slot(2);
        wait_for("room edit", [](const auto &s) { return s.room_name == "Updated" && s.members.size() == 2; });
        join_chat();
        // Let the GC observe a confirmed generic membership before signalling readiness.
        wait_for("guest membership", [&](const auto &s) {
            return mm.GetNumLobbyMembers(CSteamID(s.generic_lobby_id)) == 2;
        });
        select_slot(3);
        wait_for("kick", [](const auto &s) { return !s.active; }, 25);
        std::string frame, unsub;
        REQUIRE(GBE_BuildDotaLobbyCacheUnsubscribedPayload(found.lobby_id, unsub));
        REQUIRE(receive(gc, false, &frame) == 25 && frame == unsub);
        REQUIRE(receive(gc, false, &frame) == 7102);
        GcDecodedPacket popup;
        REQUIRE(DecodeDirectGcPacket(570, 0, 7102 | kProtoMask, frame.data(), frame.size(), popup));
        REQUIRE(popup.body == "\x08\x01");
        join(found.lobby_id);
        select_slot(5); // A fresh slot distinguishes rejoining from stale member data.
        wait_for("ownership transfer", alone);
        REQUIRE(hub.SnapshotLobby().owner_slot == 5);
        rename("Transferred");
        wait_for("old owner rejoining", [&](const auto &s) { return peer_in_slot(s, 4); });
        REQUIRE(hub.SnapshotLobby().owner_steam_id == self);
        rename("Rejoined");
        wait_for("old owner leaving", alone);
        leave();
        REQUIRE(mm.GetLobbyListSnapshot().empty());
    }
}
} // namespace

int main(int argc, char **argv) {
    REQUIRE(SteamAPI_Init());
    auto *sc = get_steam_client();
    if (argc == 2) {
        const std::string role = argv[1];
        REQUIRE(role == "host" || role == "guest");
        if (sc->settings_client->get_local_game_id().AppID() == 570)
            test_lan_peer(*sc, role == "host");
        else
            test_csgo::lan(*sc, role == "host");
        SteamAPI_Shutdown();
        std::printf("[PASS] LAN %s\n", role.c_str());
        return 0;
    }
    REQUIRE(sc->settings_client->disable_networking);
    const auto app = sc->settings_client->get_local_game_id().AppID();
    if (app != 570) {
        test_other_profiles(*sc, app);
        SteamAPI_Shutdown();
        return 0;
    }
    auto &client = *sc->steam_game_coordinator;
    auto &server = *sc->steam_gameserver_game_coordinator;
    REQUIRE(client.is_gc_initialized() && server.is_gc_initialized());
    std::string hello;
    AppendProtoVarInt(hello, 1, 100);
    send_request(client, 4006, false, hello);
    REQUIRE(receive(client, false) == 4004);
    REQUIRE(receive(client, false) == 24);
    test_delivery(client);
    // 7040 completes immediately. Listing rooms afterwards must never emit a second 25.
    for (bool wrapped : {false, true}) {
        send_request(client, 7038, wrapped);
        REQUIRE(receive(client, wrapped) == 24 && receive(client, wrapped) == 7055);
        send_request(client, 7040, wrapped);
        REQUIRE(receive(client, wrapped) == 25);
        send_request(client, 8011, wrapped);
        REQUIRE(receive(client, wrapped) == 8012);
        send_request(client, 7111, wrapped);
        REQUIRE(receive(client, wrapped) == 7112);
        REQUIRE(client.message_queue_counts().second == 0);
    }
    // Exercise real teardown between rounds, without clearing queues or resetting the hub.
    std::set<uint64> lobbies, matches;
    for (int round = 0; round < 100; ++round) {
        sc->RunCallbacks(true, false);
        std::lock_guard<std::recursive_mutex> lock(global_mutex);
        const auto [lobby, match] = test_launch(client, server, round % 2 != 0);
        REQUIRE(lobbies.insert(lobby).second && matches.insert(match).second);
    }
    std::puts("[PASS] 100 consecutive GC matches (50 direct, 50 wrapped)");
    test_guest_join(client);
    test_roster_commits(client, server);
    test_reconnect(client, server);
    for (bool wrapped : {false, true}) {
        test_signout(client, server, wrapped);
        test_abandon(client, server, wrapped);
        test_disconnect(client, server, wrapped);
        test_restart(client, server, wrapped);
    }
    test_discard_on_shutdown(client, server);
    test_stale_work(client, server);

    // Shut down mid-match. Unlike a server-only GC restart, a new Steam client
    // in the same process must not inherit a lobby or replay its queued work.
    auto &hub = GetDotaSessionHub();
    REQUIRE(hub.SnapshotLobby().active);
    const auto generation = hub.session_generation();
    SteamAPI_Shutdown();
    REQUIRE(!hub.SnapshotLobby().active && !hub.GetPostGameChannel().active);
    REQUIRE(hub.session_generation() != generation);
    REQUIRE(SteamAPI_Init());
    sc = get_steam_client();
    REQUIRE(sc->steam_game_coordinator->message_queue_counts().second == 0);
    REQUIRE(sc->steam_gameserver_game_coordinator->message_queue_counts().second == 0);
    SteamAPI_Shutdown();
    std::puts("[PASS] GC lifecycle integration tests");
    return 0;
}
