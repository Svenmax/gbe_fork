#ifndef GBE_DOTA_SESSION_HUB_H
#define GBE_DOTA_SESSION_HUB_H

#include "dota2/dota_session_state.h"
#include "dota2/econ_unlock_items.h"

namespace gbe {
namespace dota {

struct VpkItemSchemaCache {
    bool loaded{};
    bool disabled{};
    std::vector<GBE_DotaItemDef> item_defs;
    GBE_DotaStyleUnlockInfo style_unlock{};
};

// Process-wide Single Source of Truth coordinating Client GC (`is_server=false`),
// Server GC (`is_server=true`), and P2P Reconnect Interception in a Dota 2 Listen Server.
// Replaces scattered file/function-local static globals with structured `[LOBBY_FSM]` transition logs.
class DotaSessionHub {
public:
    const GBE_SharedDotaLobbyState &shared_lobby() const noexcept { return shared_lobby_; }

    // Publishes a new shared lobby snapshot. When `is_server == false` and `lobby_id` matches
    // the active shared lobby, monotonic `state`/`game_state`/`server_id` guards prevent the
    // Client GC from regressing state already advanced by the Server GC.
    void PublishSharedLobby(
        const GBE_SharedDotaLobbyState &candidate,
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

    // Deferred Normal Signout (`7004 -> 7005 -> 26 POSTGAME -> 25 CacheUnsubscribed`) lifecycle
    void ArmNormalSignoutAfter25(
        uint64 lobby_id,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr);
    bool IsNormalSignoutPendingAfter25() const noexcept { return pending_normal_signout_after_25_; }
    bool ConsumeNormalSignoutAfter25(
        uint64 *out_lobby_id,
        const char *reason,
        bool is_server = false,
        const void *gc_inst = nullptr);
    void ClearNormalSignoutAfter25() noexcept;

    // Cached ServerHello context for priming ServerWelcome
    void RecordServerHello(const GBE_DotaServerHelloContext &ctx) noexcept { last_server_hello_ = ctx; }
    const GBE_DotaServerHelloContext &last_server_hello() const noexcept { return last_server_hello_; }

    // Monotonic SO cache version & once-per-match equipped broadcast tracker
    uint64 NextEquipCacheVersion() noexcept;
    bool TryMarkMatchEquippedBroadcastSent(uint64 match_id) noexcept {
        if (match_id == 0 || last_broadcast_match_id_ == match_id)
            return false;
        last_broadcast_match_id_ = match_id;
        return true;
    }

    // VPK schema & loot list caches
    GBE_DotaLootListData &vpk_loot_data() noexcept { return vpk_loot_data_; }
    const GBE_DotaLootListData &vpk_loot_data() const noexcept { return vpk_loot_data_; }
    VpkItemSchemaCache &vpk_schema_cache() noexcept { return vpk_schema_cache_; }

    void ResetAllForTests() noexcept;

private:
    GBE_SharedDotaLobbyState shared_lobby_{};
    bool pending_normal_signout_after_25_{false};
    uint64 pending_normal_signout_lobby_id_{0};
    GBE_DotaServerHelloContext last_server_hello_{};
    uint64 equip_cache_version_{0};
    uint64 last_broadcast_match_id_{0};
    GBE_DotaLootListData vpk_loot_data_{};
    VpkItemSchemaCache vpk_schema_cache_{};
};

DotaSessionHub &GetDotaSessionHub() noexcept;

} // namespace dota
} // namespace gbe

#endif // GBE_DOTA_SESSION_HUB_H
