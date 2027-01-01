#pragma once
#include "csgo_gc_coordinator.h"
#include "csgo_config.h"
#include "csgo_inventory.h"
#include "csgo_inventory_messages.h"
#include "gc_common/gc_wire_envelope.h"
#include <chrono>

namespace gbe::csgo {

struct CsgoGcCoordinator::Impl {
    using Packet = gc::GcDecodedPacket;
    using Clock = std::chrono::steady_clock;

    Steam_Game_Coordinator &host;
    Networking &network;
    const uint32_t app;
    const uint64_t id;
    const bool server;
    const bool disableNetworking;
    GCConfig config;
    std::unique_ptr<Inventory> inventory;
    gc::GcDeliveryContext delivery;
    enum class ServerWelcome { Pending, Provisional, Confirmed };
    ServerWelcome serverWelcome{ServerWelcome::Pending};

    Impl(Steam_Game_Coordinator &, Settings &, Networking &, Local_Storage &);
    uint32_t AccountId() const { return static_cast<uint32_t>(id); }
    void Send(uint32_t type, const google::protobuf::MessageLite &message, const Packet *request = nullptr);
    bool Hello(const Packet &request);
    void SendServerWelcome(const Packet *request);
    bool Profile(const Packet &request);
    CMsgGCCStrike15_v2_MatchmakingGC2ClientHello MatchmakingHello() const;
    bool HandleInventory(const Packet &request);
    void HandleLegacy(uint32_t type, const void *data, uint32_t size);
    void Publish(const InventoryChangeMessages &result);

    // One active game server per client. A server tracks each connected user separately.
    struct Peer {
        // Zero while the transport is down but the player is still in the game.
        uint64_t session{};
        Clock::time_point nextRequest{};
        CMsgSOCacheSubscribed cache;
    };
    std::unordered_map<uint64_t, Peer> players;
    uint64_t serverId{};
    uint64_t session{};
    bool snapshotPending{};
    Clock::time_point leaseUntil{};
    Clock::time_point nextSnapshot{};
    bool SendLan(uint64_t peer, const InventorySession &message);
    void EndSubscription(uint64_t owner, Peer &peer);
    void SendSnapshot();
    void ReceiveSnapshot(uint64_t owner, Peer &peer, const CMsgSOCacheSubscribed &cache);
    void ForwardKill(const CMsgIncrementKillCountAttribute &increment);
    void Acknowledge(const CMsgItemAcknowledged &message);
};

} // namespace gbe::csgo
