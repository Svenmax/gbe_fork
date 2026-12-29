#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_so_proto_builders.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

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
    REQUIRE(BuildInnerGcProtoPayload(emsg, false, 0, body, packet));
    if (wrapped) {
        std::string outer;
        AppendProtoVarInt(outer, 1, 570);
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

uint32 receive(GC &gc, bool wrapped) {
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
    }
    return MaskEMsg(type);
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

void test_signout(GC &client, GC &server, bool wrapped) {
    start_match(client, server);
    auto &hub = GetDotaSessionHub();
    std::string inventory;
    REQUIRE(GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(1, hub.SnapshotLobby().owner_steam_id, inventory));
    client.push_incoming_message(25 | kProtoMask, inventory);
    server.push_incoming_message(25 | kProtoMask, inventory);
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
    server.push_incoming_message(25 | kProtoMask, unsub);
    REQUIRE(receive(server, false) == 25);
    REQUIRE(hub.SnapshotLobby().active);
}

void test_stale_work(GC &client, GC &server) {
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
} // namespace

int main() {
    auto *sc = get_steam_client();
    REQUIRE(sc->settings_client->disable_networking);
    auto &client = *sc->steam_game_coordinator;
    auto &server = *sc->steam_gameserver_game_coordinator;
    REQUIRE(client.is_gc_initialized() && server.is_gc_initialized());
    for (bool wrapped : {false, true}) {
        test_signout(client, server, wrapped);
        test_abandon(client, server, wrapped);
        test_disconnect(client, server, wrapped);
        test_restart(client, server, wrapped);
    }
    test_discard_on_shutdown(client, server);
    test_stale_work(client, server);
    std::puts("[PASS] GC lifecycle integration tests");
}
