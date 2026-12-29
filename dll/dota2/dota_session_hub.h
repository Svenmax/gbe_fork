#ifndef GBE_DOTA_SESSION_HUB_H
#define GBE_DOTA_SESSION_HUB_H

#include "dota2/dota_session_state.h"
#include "dota2/econ_unlock_items.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <utility>

struct GBE_DotaReconnectContext;

namespace gbe {
namespace dota {

// Parses a host-order IPv4 address from a Dota 2 connect string ("A.B.C.D:port" or "+connect A.B.C.D:port").
uint32 ParseDotaConnectEndpointIPv4(const std::string &connect) noexcept;

// Returns true if any non-owner member in `lobby.members` currently has `connected == true`.
bool HasConnectedRemoteLobbyMember(const DotaLobbyState &lobby) noexcept;

// Returns true when an active LAN match in `state == 2` already has a routable connect endpoint
// and either a connected remote player or `game_state >= 2`, preventing periodic `4508` updates
// on multi-NIC / dual-VPN hosts from overwriting the live server address mid-match.
bool ShouldLockActiveMatchConnectEndpoint(const DotaLobbyState &lobby) noexcept;

// Selects the optimal host-order IPv4 for a Dota 2 LAN listen server across multi-NIC / virtual-LAN hosts:
// 1. Local IPs specifically verified/routed toward the remote player(s) in the active lobby (or prior match peer).
// 2. Previously verified local listen-server IP from a match hosted by this machine (if still peer-reachable).
// 3. Source 2's bound/primary local server IP (`4508` `private_ip` / OS primary IP) when genuinely remote-peer-verified
//    (or when no remote-peer announce IPs exist yet and `network_own_ip` is unroutable).
// 4. Remote-peer-verified IPs (`peer_verified_ips`, strictly excluding self-broadcast echoes).
// 5. Fallback `network_own_ip` / `server_private_ip` (single-PC / pre-announce LAN / offline loopback).
uint32 SelectPreferredDotaLanServerIp(
    uint32 verified_remote_ip,
    uint32 server_private_ip,
    uint32 network_own_ip,
    const std::vector<uint32> &peer_verified_ips,
    const std::vector<uint32> &lobby_member_local_ips = {}) noexcept;

struct VpkItemSchemaCache {
    bool loaded{};
    bool disabled{};
    std::vector<GBE_DotaItemDef> item_defs;
    GBE_DotaStyleUnlockInfo style_unlock{};
};

// Post-signout chat channel context retained briefly after normal 7004/25 signout resets
// the active match lobby, allowing the client's closing 7272 LeaveChatChannel sequence
// to reply 7010/7014 and leave the generic matchmaking lobby cleanly.
struct DotaPostGameChannelState {
    bool active{};
    uint64 lobby_id{};
    uint64 generic_lobby_id{};
    uint64 chat_channel_id{};
    std::string chat_channel_name;
};

// Process-wide Single Source of Truth coordinating Client GC (`is_server=false`),
// Server GC (`is_server=true`), and P2P Reconnect Interception in a Dota 2 Listen Server.
// Owns the sole authoritative in-process `DotaLobbyState` with monotonic FSM guards and
// structured `[LOBBY_FSM]` transition logs.
class DotaSessionHub {
public:
    DotaLobbyState shared_lobby() const { return SnapshotLobby(); }
    DotaLobbyState SnapshotLobby(uint64 *revision = nullptr) const;
    uint64 lobby_revision() const noexcept;
    // Changes on session boundaries, not ordinary member/metadata updates.
    uint64 session_generation() const noexcept;
    bool FillReconnectContext(GBE_DotaReconnectContext *out) const noexcept;

    // Atomically mutates the single authoritative in-process DotaLobbyState under lock,
    // enforcing monotonic state/game_state/server_id guards (unless `is_server == true` or
    // `allow_client_override == true`), hero preservation, reconnect re-arming, and `[LOBBY_FSM]` logs.
    template <typename Fn>
    DotaLobbyState MutateLobby(
        const char *reason,
        bool is_server,
        const void *gc_inst,
        Fn &&mutator,
        bool allow_client_override = false) {
        auto updated = TryMutateLobby(reason, is_server, gc_inst, [&](DotaLobbyState &next) {
            std::forward<Fn>(mutator)(next);
            return true;
        }, allow_client_override);
        return std::move(*updated);
    }

    // A false result discards the candidate without incrementing the revision or publishing KV.
    template <typename Fn>
    std::optional<DotaLobbyState> TryMutateLobby(
        const char *reason,
        bool is_server,
        const void *gc_inst,
        Fn &&mutator,
        bool allow_client_override = false) {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        DotaLobbyState next = shared_lobby_;
        if (!std::forward<Fn>(mutator)(next))
            return std::nullopt;
        if (next.active && next.lobby_id != 0)
            next.valid = true;
        CommitLobbyLocked(std::move(next), reason, is_server, gc_inst, allow_client_override);
        return shared_lobby_;
    }

    // Replaces the authoritative lobby state with `candidate` (enforcing monotonic guards).
    void PublishSharedLobby(
        const DotaLobbyState &candidate,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr);

    // Updates `connect` and/or `server_id` in place if `shared_lobby_.valid && shared_lobby_.lobby_id == lobby_id`.
    void UpdateSharedLobbyEndpoint(
        uint64 lobby_id,
        const std::string *new_connect,
        const uint64 *new_server_id,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr);

    void ResetSharedLobby(
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr);

    // Process-wide abandoned lobby suppression (prevents stale launch/runtime messages from reviving an abandoned match)
    bool IsAbandonedLobbySuppressed(uint64 lobby_id) const noexcept;
    void MarkAbandonedLobbySuppressed(
        uint64 lobby_id,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr) noexcept;
    void ClearAbandonedLobbySuppression(
        uint64 lobby_id,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr) noexcept;
    uint64 suppressed_abandon_lobby_id() const noexcept;

    // Post-signout chat channel state (bridges Server GC 25 finalize -> Client GC 7272 close)
    void SetPostGameChannel(const DotaPostGameChannelState &state) noexcept;
    DotaPostGameChannelState GetPostGameChannel() const;
    void ClearPostGameChannel() noexcept;

    // Cached ServerHello context for priming ServerWelcome (thread-safe value snapshot)
    void RecordServerHello(const GBE_DotaServerHelloContext &ctx) noexcept;
    GBE_DotaServerHelloContext last_server_hello() const noexcept;

    // Listen-server bound IP (`4508` private_ip) & proven remote-connected UDP IP tracking across rematches
    void RecordServerPrivateIp(uint32 host_order_ip) noexcept;
    uint32 known_server_private_ip() const noexcept;
    void RecordVerifiedRemoteConnectIp(uint32 host_order_ip) noexcept;
    uint32 verified_remote_connect_ip() const noexcept;
    void RecordVerifiedPeerServerIp(uint32 host_order_ip) noexcept;
    uint32 verified_peer_server_ip() const noexcept;

    // Monotonic SO cache version & once-per-match equipped broadcast tracker
    uint64 NextEquipCacheVersion() noexcept;
    bool TryMarkMatchEquippedBroadcastSent(uint64 match_id) noexcept;

    // Host self-cosmetics & wearable refresh lifecycle (lobby-bound one-shots + last 2569 modified items)
    void RecordLastEquipModifiedItems(uint32 hero_id, const std::vector<uint64> &item_ids);
    std::vector<uint64> GetLastEquipModifiedItemsForHero(uint32 hero_id) const;
    bool HasPushedHostPreGameEquip(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) const noexcept;
    void MarkHostPreGameEquipPushed(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) noexcept;
    bool HasRefreshedHostLocalWearables(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) const noexcept;
    void MarkHostLocalWearablesRefreshed(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) noexcept;
    void ClearHostLocalWearablesRefreshed() noexcept;
    void ClearHostWearableOneShots() noexcept;

    // Thread-safe VPK schema & loot list caches (initialized once under vpk_mutex_, immutable thereafter)
    const VpkItemSchemaCache &EnsureVpkSchemaLoaded();
    const GBE_DotaLootListData &GetVpkLootData();

    // Called when the owning Steam client is destroyed, never on a single GC restart.
    void ResetSession() noexcept;
    void ResetAllForTests() noexcept;

private:
    void CommitLobbyLocked(
        DotaLobbyState &&next,
        const char *reason,
        bool is_server,
        const void *gc_inst,
        bool allow_client_override);

    mutable std::recursive_mutex mutex_;
    DotaLobbyState shared_lobby_{};
    uint64 lobby_revision_{0};
    uint64 suppressed_abandon_lobby_id_{0};
    uint64 session_generation_{0};
    DotaPostGameChannelState postgame_channel_{};
    GBE_DotaServerHelloContext last_server_hello_{};
    uint32 known_server_private_ip_{0};
    uint32 verified_remote_connect_ip_{0};
    uint32 verified_peer_server_ip_{0};
    uint64 equip_cache_version_{0};
    uint64 last_broadcast_match_id_{0};
    uint32 last_equip_modified_hero_id_{0};
    std::vector<uint64> last_equip_modified_item_ids_;
    uint64 pregame_equip_pushed_lobby_id_{0};
    uint64 pregame_equip_pushed_owner_steam_id_{0};
    uint32 pregame_equip_pushed_hero_id_{0};
    uint64 local_wearables_refreshed_lobby_id_{0};
    uint64 local_wearables_refreshed_owner_steam_id_{0};
    uint32 local_wearables_refreshed_hero_id_{0};
    mutable std::mutex vpk_mutex_;
    std::atomic<bool> vpk_initialized_{false};
    GBE_DotaLootListData vpk_loot_data_{};
    VpkItemSchemaCache vpk_schema_cache_{};
};

DotaSessionHub &GetDotaSessionHub() noexcept;

} // namespace dota
} // namespace gbe

#endif // GBE_DOTA_SESSION_HUB_H
