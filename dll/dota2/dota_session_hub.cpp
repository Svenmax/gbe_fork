#include "dota2/dota_session_hub.h"
#include "dll/gbe_dota_reconnect_shared.h"
#include "dll/lan_ip_filter.h"
#include "diag/gbe_diag_log.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

std::atomic<bool> GBE_dota_reconnect_eligible{true};

bool GBE_GetDotaReconnectContext(GBE_DotaReconnectContext *out) {
    return gbe::dota::GetDotaSessionHub().FillReconnectContext(out);
}

namespace gbe {
namespace dota {

namespace {

const char *RoleLabel(bool is_server) noexcept {
    return is_server ? "SERVER_GC" : "CLIENT_GC";
}

} // namespace

uint32 ParseDotaConnectEndpointIPv4(const std::string &connect) noexcept {
    if (connect.empty())
        return 0u;

    size_t pos = 0;
    while (pos < connect.size() && std::isspace(static_cast<unsigned char>(connect[pos])))
        ++pos;

    constexpr const char kConnectPrefix[] = "+connect";
    constexpr size_t kConnectPrefixLen = sizeof(kConnectPrefix) - 1u;
    if (connect.compare(pos, kConnectPrefixLen, kConnectPrefix) == 0 &&
        (pos + kConnectPrefixLen == connect.size() ||
         std::isspace(static_cast<unsigned char>(connect[pos + kConnectPrefixLen])))) {
        pos += kConnectPrefixLen;
        while (pos < connect.size() && std::isspace(static_cast<unsigned char>(connect[pos])))
            ++pos;
    }

    size_t end = pos;
    while (end < connect.size() &&
           !std::isspace(static_cast<unsigned char>(connect[end])) &&
           connect[end] != ';' &&
           connect[end] != ',') {
        ++end;
    }
    if (end <= pos)
        return 0u;

    const std::string token = connect.substr(pos, end - pos);
    unsigned int o1 = 0, o2 = 0, o3 = 0, o4 = 0, port = 0;
    if (std::sscanf(token.c_str(), "%u.%u.%u.%u:%u", &o1, &o2, &o3, &o4, &port) != 5)
        return 0u;
    if (o1 > 255u || o2 > 255u || o3 > 255u || o4 > 255u || port == 0u || port > 65535u)
        return 0u;

    return (o1 << 24u) | (o2 << 16u) | (o3 << 8u) | o4;
}

bool HasConnectedRemoteLobbyMember(const DotaLobbyState &lobby) noexcept {
    for (const auto &member : lobby.members) {
        if (member.steam_id == 0ull || member.steam_id == lobby.owner_steam_id)
            continue;
        if (member.connected)
            return true;
    }
    return false;
}

bool ShouldLockActiveMatchConnectEndpoint(const DotaLobbyState &lobby) noexcept {
    if (!lobby.valid || !lobby.active || !lobby.lan || lobby.state != 2u)
        return false;
    const uint32 current_ip = ParseDotaConnectEndpointIPv4(lobby.connect);
    if (::gbe::net::IsPoisonLanAnnounceIPv4(current_ip))
        return false;
    return HasConnectedRemoteLobbyMember(lobby) || lobby.game_state >= 2u;
}

uint32 SelectPreferredDotaLanServerIp(
    uint32 verified_remote_ip,
    uint32 server_private_ip,
    uint32 network_own_ip,
    const std::vector<uint32> &peer_verified_ips,
    const std::vector<uint32> &lobby_member_local_ips) noexcept {
    const auto is_routable = [](uint32 ip) noexcept {
        return !::gbe::net::IsPoisonLanAnnounceIPv4(ip);
    };
    const auto in_vec = [](const std::vector<uint32> &vec, uint32 ip) noexcept {
        return std::find(vec.begin(), vec.end(), ip) != vec.end();
    };

    if (!lobby_member_local_ips.empty()) {
        if (is_routable(verified_remote_ip) && in_vec(lobby_member_local_ips, verified_remote_ip))
            return verified_remote_ip;
        if (is_routable(server_private_ip) && in_vec(lobby_member_local_ips, server_private_ip))
            return server_private_ip;
        for (uint32 member_ip : lobby_member_local_ips) {
            if (is_routable(member_ip))
                return member_ip;
        }
    }

    if (is_routable(verified_remote_ip) &&
        (peer_verified_ips.empty() || in_vec(peer_verified_ips, verified_remote_ip))) {
        return verified_remote_ip;
    }

    if (is_routable(server_private_ip)) {
        if (!peer_verified_ips.empty() && in_vec(peer_verified_ips, server_private_ip))
            return server_private_ip;
        if (peer_verified_ips.empty() && !is_routable(network_own_ip))
            return server_private_ip;
    }

    for (uint32 peer_ip : peer_verified_ips) {
        if (is_routable(peer_ip))
            return peer_ip;
    }

    if (is_routable(network_own_ip))
        return network_own_ip;

    if (!::gbe::net::IsPoisonConnectIPv4(server_private_ip))
        return server_private_ip;
    if (!::gbe::net::IsPoisonConnectIPv4(network_own_ip))
        return network_own_ip;
    return 0u;
}

DotaSessionHub &GetDotaSessionHub() noexcept {
    static DotaSessionHub s_hub;
    return s_hub;
}

DotaLobbyState DotaSessionHub::SnapshotLobby() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return shared_lobby_;
}

uint64 DotaSessionHub::lobby_revision() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return lobby_revision_;
}

bool DotaSessionHub::FillReconnectContext(GBE_DotaReconnectContext *out) const noexcept {
    if (!out)
        return false;

    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!shared_lobby_.valid || !shared_lobby_.active)
        return false;
    if (shared_lobby_.abandon_postgame_active || shared_lobby_.state >= 3u)
        return false;
    if (suppressed_abandon_lobby_id_ != 0 && shared_lobby_.lobby_id == suppressed_abandon_lobby_id_)
        return false;
    if (shared_lobby_.state != 2u && shared_lobby_.game_state < 2u)
        return false;
    if (shared_lobby_.connect.empty())
        return false;
    if (shared_lobby_.server_id == 0)
        return false;

    out->server_id = shared_lobby_.server_id;
    out->game_state = shared_lobby_.game_state;
    std::strncpy(out->connect, shared_lobby_.connect.c_str(), sizeof(out->connect) - 1);
    out->connect[sizeof(out->connect) - 1] = '\0';
    out->owner_steam_id = shared_lobby_.owner_steam_id;
    return true;
}

void DotaSessionHub::CommitLobbyLocked(
    const DotaLobbyState &prev,
    DotaLobbyState &&candidate,
    const char *reason,
    bool is_server,
    const void *gc_inst,
    bool allow_client_override) {
    DotaLobbyState next = std::move(candidate);

    // Preserve monotonic state/game_state/server_id when Client GC updates onto the same active lobby.
    if (!is_server && !allow_client_override && prev.valid && prev.lobby_id != 0 && prev.lobby_id == next.lobby_id) {
        if (prev.state > next.state)
            next.state = prev.state;
        if (prev.game_state > next.game_state)
            next.game_state = prev.game_state;
        if (next.server_id == 0 && prev.server_id != 0 && next.match_id != 0)
            next.server_id = prev.server_id;
    }

    // Preserve known hero assignments and member persona names across Client/Server GC updates
    // on the same active lobby (e.g., Client GC infers owner_hero_id from 2569 before Server GC
    // receives PLAYER_HERO in 7034, or Server GC updates member connectivity without Friends/KV names).
    if (prev.valid && prev.active && next.active &&
        prev.lobby_id != 0 && prev.lobby_id == next.lobby_id) {
        if (prev.owner_steam_id != 0 && prev.owner_steam_id == next.owner_steam_id &&
            next.owner_hero_id == 0u && prev.owner_hero_id != 0u) {
            next.owner_hero_id = prev.owner_hero_id;
        }
        for (auto &member : next.members) {
            if (member.steam_id == 0ull)
                continue;
            for (const auto &prev_member : prev.members) {
                if (prev_member.steam_id == member.steam_id) {
                    if (prev.owner_steam_id != 0 && prev.owner_steam_id == next.owner_steam_id &&
                        member.hero_id == 0u && prev_member.hero_id != 0u) {
                        member.hero_id = prev_member.hero_id;
                    }
                    if (member.name.empty() && !prev_member.name.empty()) {
                        member.name = prev_member.name;
                    }
                    break;
                }
            }
        }
    }

    if (prev.lobby_id != next.lobby_id || !next.active) {
        ClearHostWearableOneShots();
        last_equip_modified_hero_id_ = 0;
        last_equip_modified_item_ids_.clear();
    }

    if (prev.lobby_id != next.lobby_id ||
        (next.server_id != 0 && prev.server_id != next.server_id) ||
        next.game_state < 2u) {
        GBE_dota_reconnect_eligible.store(true);
    }

    const bool fsm_changed =
        prev.valid != next.valid ||
        prev.active != next.active ||
        prev.lobby_id != next.lobby_id ||
        prev.state != next.state ||
        prev.game_state != next.game_state ||
        prev.launch_phase != next.launch_phase ||
        prev.server_id != next.server_id ||
        prev.connect != next.connect;

    shared_lobby_ = std::move(next);
    if (shared_lobby_.valid && shared_lobby_.active && shared_lobby_.state == 2u &&
        HasConnectedRemoteLobbyMember(shared_lobby_)) {
        const uint32 connected_ip = ParseDotaConnectEndpointIPv4(shared_lobby_.connect);
        if (!::gbe::net::IsPoisonLanAnnounceIPv4(connected_ip)) {
            if (is_server) {
                verified_remote_connect_ip_ = connected_ip;
            } else {
                verified_peer_server_ip_ = connected_ip;
            }
        }
    }
    ++lobby_revision_;

    if (fsm_changed) {
        GBE_DIAG_INST(
            ::gbe::diag::Level::Info,
            RoleLabel(is_server),
            gc_inst,
            "LOBBY_FSM",
            "transition lobby=%llu->%llu active:%u->%u state:%u->%u game_state:%u->%u phase:%s->%s server:0x%llx->0x%llx connect='%s' rev=%llu reason=%s",
            static_cast<unsigned long long>(prev.lobby_id),
            static_cast<unsigned long long>(shared_lobby_.lobby_id),
            prev.active ? 1u : 0u,
            shared_lobby_.active ? 1u : 0u,
            prev.state,
            shared_lobby_.state,
            prev.game_state,
            shared_lobby_.game_state,
            GBE_DescribeDotaLaunchPhase(prev.launch_phase),
            GBE_DescribeDotaLaunchPhase(shared_lobby_.launch_phase),
            static_cast<unsigned long long>(prev.server_id),
            static_cast<unsigned long long>(shared_lobby_.server_id),
            shared_lobby_.connect.c_str(),
            static_cast<unsigned long long>(lobby_revision_),
            reason ? reason : "unknown");
    }
}

void DotaSessionHub::PublishSharedLobby(
    const DotaLobbyState &candidate,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const DotaLobbyState prev = shared_lobby_;
    DotaLobbyState next = candidate;
    next.valid = true;
    // Note: in PublishSharedLobby, if `next.match_id == 0` (e.g. unit test setting server_id directly),
    // preserve `prev.server_id` whenever `next.server_id == 0 && prev.server_id != 0` on same lobby_id.
    if (!is_server && prev.valid && prev.lobby_id != 0 && prev.lobby_id == next.lobby_id) {
        if (next.server_id == 0 && prev.server_id != 0)
            next.server_id = prev.server_id;
    }
    CommitLobbyLocked(prev, std::move(next), reason, is_server, gc_inst, false);
}

void DotaSessionHub::UpdateSharedLobbyEndpoint(
    uint64 lobby_id,
    const std::string *new_connect,
    const uint64 *new_server_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!shared_lobby_.valid || shared_lobby_.lobby_id != lobby_id)
        return;

    bool changed = false;
    if (new_connect && shared_lobby_.connect != *new_connect) {
        shared_lobby_.connect = *new_connect;
        GBE_dota_reconnect_eligible.store(true);
        changed = true;
    }
    if (new_server_id && shared_lobby_.server_id != *new_server_id) {
        shared_lobby_.server_id = *new_server_id;
        GBE_dota_reconnect_eligible.store(true);
        changed = true;
    }

    if (changed) {
        ++lobby_revision_;
        GBE_DIAG_INST(
            ::gbe::diag::Level::Info,
            RoleLabel(is_server),
            gc_inst,
            "LOBBY_FSM",
            "endpoint_update lobby=%llu server=0x%llx connect='%s' rev=%llu reason=%s",
            static_cast<unsigned long long>(lobby_id),
            static_cast<unsigned long long>(shared_lobby_.server_id),
            shared_lobby_.connect.c_str(),
            static_cast<unsigned long long>(lobby_revision_),
            reason ? reason : "unknown");
    }
}

void DotaSessionHub::ResetSharedLobby(
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (shared_lobby_.valid || shared_lobby_.lobby_id != 0) {
        GBE_DIAG_INST(
            ::gbe::diag::Level::Info,
            RoleLabel(is_server),
            gc_inst,
            "LOBBY_FSM",
            "reset_shared_lobby prev_lobby=%llu prev_state=%u prev_game_state=%u reason=%s",
            static_cast<unsigned long long>(shared_lobby_.lobby_id),
            shared_lobby_.state,
            shared_lobby_.game_state,
            reason ? reason : "unknown");
    }
    shared_lobby_ = DotaLobbyState{};
    ++lobby_revision_;
    ClearHostWearableOneShots();
    last_equip_modified_hero_id_ = 0;
    last_equip_modified_item_ids_.clear();
    GBE_dota_reconnect_eligible.store(true);
}

bool DotaSessionHub::IsAbandonedLobbySuppressed(uint64 lobby_id) const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return lobby_id != 0 && suppressed_abandon_lobby_id_ == lobby_id;
}

void DotaSessionHub::MarkAbandonedLobbySuppressed(
    uint64 lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) noexcept {
    if (lobby_id == 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    suppressed_abandon_lobby_id_ = lobby_id;
    GBE_DIAG_INST(
        ::gbe::diag::Level::Info,
        RoleLabel(is_server),
        gc_inst,
        "LOBBY_FSM",
        "suppress_abandoned_lobby lobby=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        reason ? reason : "unknown");
}

void DotaSessionHub::ClearAbandonedLobbySuppression(
    uint64 lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lobby_id == 0 || suppressed_abandon_lobby_id_ != lobby_id)
        return;
    suppressed_abandon_lobby_id_ = 0;
    GBE_DIAG_INST(
        ::gbe::diag::Level::Info,
        RoleLabel(is_server),
        gc_inst,
        "LOBBY_FSM",
        "clear_abandoned_lobby_suppression lobby=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        reason ? reason : "unknown");
}

uint64 DotaSessionHub::suppressed_abandon_lobby_id() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return suppressed_abandon_lobby_id_;
}

void DotaSessionHub::ArmNormalSignoutAfter25(
    uint64 lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    pending_normal_signout_after_25_ = true;
    pending_normal_signout_lobby_id_ = lobby_id;
    GBE_DIAG_INST(
        ::gbe::diag::Level::Info,
        RoleLabel(is_server),
        gc_inst,
        "LOBBY_FSM",
        "arm_normal_signout_after_25 lobby=%llu reason=%s",
        static_cast<unsigned long long>(lobby_id),
        reason ? reason : "unknown");
}

bool DotaSessionHub::IsNormalSignoutPendingAfter25() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return pending_normal_signout_after_25_;
}

bool DotaSessionHub::ConsumeNormalSignoutAfter25(
    uint64 *out_lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!pending_normal_signout_after_25_)
        return false;
    const uint64 lid = pending_normal_signout_lobby_id_;
    pending_normal_signout_after_25_ = false;
    pending_normal_signout_lobby_id_ = 0;
    if (out_lobby_id)
        *out_lobby_id = lid;
    GBE_DIAG_INST(
        ::gbe::diag::Level::Info,
        RoleLabel(is_server),
        gc_inst,
        "LOBBY_FSM",
        "consume_normal_signout_after_25 lobby=%llu reason=%s",
        static_cast<unsigned long long>(lid),
        reason ? reason : "unknown");
    return true;
}

void DotaSessionHub::ClearNormalSignoutAfter25() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    pending_normal_signout_after_25_ = false;
    pending_normal_signout_lobby_id_ = 0;
}

void DotaSessionHub::SetPostGameChannel(const DotaPostGameChannelState &state) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    postgame_channel_ = state;
}

DotaPostGameChannelState DotaSessionHub::GetPostGameChannel() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return postgame_channel_;
}

void DotaSessionHub::ClearPostGameChannel() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    postgame_channel_ = DotaPostGameChannelState{};
}

void DotaSessionHub::RecordServerHello(const GBE_DotaServerHelloContext &ctx) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    last_server_hello_ = ctx;
}

GBE_DotaServerHelloContext DotaSessionHub::last_server_hello() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return last_server_hello_;
}

const VpkItemSchemaCache &DotaSessionHub::EnsureVpkSchemaLoaded() {
    if (vpk_initialized_.load(std::memory_order_acquire))
        return vpk_schema_cache_;

    std::lock_guard<std::mutex> vpk_lock(vpk_mutex_);
    if (vpk_initialized_.load(std::memory_order_relaxed))
        return vpk_schema_cache_;

    vpk_schema_cache_.loaded = true;
    const char *env_disable = std::getenv("GBE_DOTA_UNLOCK_ITEMS");
    if (env_disable && std::strcmp(env_disable, "0") == 0) {
        vpk_schema_cache_.disabled = true;
        GBE_DIAG_DEBUG("GC_DOTA_ITEMS", "VPK item unlock disabled via GBE_DOTA_UNLOCK_ITEMS=0");
    } else {
        auto vpk_data = GBE_LoadAllDotaItemsFromVpk();
        vpk_schema_cache_.item_defs = std::move(vpk_data.item_defs);
        vpk_schema_cache_.style_unlock = vpk_data.style_unlock;
        vpk_loot_data_ = std::move(vpk_data.loot_data);
        GBE_DIAG_DEBUG(
            "GC_DOTA_ITEMS",
            "loaded %zu cosmetic item defs from VPK items_game.txt (style_unlock_attrs=%s loot_lists=%zu treasures=%zu tools=%zu bundles=%zu)",
            vpk_schema_cache_.item_defs.size(),
            vpk_schema_cache_.style_unlock.found ? "found" : "not_found",
            vpk_loot_data_.loot_lists.size(),
            vpk_loot_data_.treasure_to_loot_list.size(),
            vpk_loot_data_.tool_to_loot_list.size(),
            vpk_loot_data_.bundle_contents.size());

        const auto &sd = vpk_data.style_diag;
        GBE_DIAG_DEBUG("GC_DOTA_STYLES", "multi_style_items=%u locked=%u", sd.multi_style_items, sd.items_with_locked_styles);
        for (const auto &[field_name, count] : sd.style_field_counts) {
            GBE_DIAG_DEBUG("GC_DOTA_STYLES", "  field: %s count=%u", field_name.c_str(), count);
        }
        for (const auto &sample : sd.samples) {
            GBE_DIAG_DEBUG("GC_DOTA_STYLES", "  sample def=%u styles=%u style1=[%s]",
                           sample.def_index, sample.num_styles, sample.style1_fields.c_str());
        }
    }

    vpk_initialized_.store(true, std::memory_order_release);
    return vpk_schema_cache_;
}

const GBE_DotaLootListData &DotaSessionHub::GetVpkLootData() {
    (void)EnsureVpkSchemaLoaded();
    return vpk_loot_data_;
}

void DotaSessionHub::RecordServerPrivateIp(uint32 host_order_ip) noexcept {
    if (::gbe::net::IsPoisonLanAnnounceIPv4(host_order_ip))
        return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    known_server_private_ip_ = host_order_ip;
}

uint32 DotaSessionHub::known_server_private_ip() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return known_server_private_ip_;
}

void DotaSessionHub::RecordVerifiedRemoteConnectIp(uint32 host_order_ip) noexcept {
    if (::gbe::net::IsPoisonLanAnnounceIPv4(host_order_ip))
        return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    verified_remote_connect_ip_ = host_order_ip;
}

uint32 DotaSessionHub::verified_remote_connect_ip() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return verified_remote_connect_ip_;
}

void DotaSessionHub::RecordVerifiedPeerServerIp(uint32 host_order_ip) noexcept {
    if (::gbe::net::IsPoisonLanAnnounceIPv4(host_order_ip))
        return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    verified_peer_server_ip_ = host_order_ip;
}

uint32 DotaSessionHub::verified_peer_server_ip() const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return verified_peer_server_ip_;
}

uint64 DotaSessionHub::NextEquipCacheVersion() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (equip_cache_version_ == 0) {
        equip_cache_version_ = static_cast<uint64>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
    }
    return ++equip_cache_version_;
}

bool DotaSessionHub::TryMarkMatchEquippedBroadcastSent(uint64 match_id) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (match_id == 0 || last_broadcast_match_id_ == match_id)
        return false;
    last_broadcast_match_id_ = match_id;
    return true;
}

void DotaSessionHub::RecordLastEquipModifiedItems(uint32 hero_id, const std::vector<uint64> &item_ids) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (hero_id != 0u && last_equip_modified_hero_id_ == hero_id) {
        // Accumulate all item IDs touched on this hero across multiple Strategy Time set swaps
        // (e.g. Set A -> B -> C -> D) so Showcase / Pre-Game SOUpdate(26) clears every earlier
        // unequipped set, not just the immediately preceding one.
        for (uint64 id : item_ids) {
            if (std::find(last_equip_modified_item_ids_.begin(), last_equip_modified_item_ids_.end(), id) ==
                last_equip_modified_item_ids_.end()) {
                last_equip_modified_item_ids_.push_back(id);
            }
        }
        return;
    }
    last_equip_modified_hero_id_ = hero_id;
    last_equip_modified_item_ids_ = item_ids;
}

std::vector<uint64> DotaSessionHub::GetLastEquipModifiedItemsForHero(uint32 hero_id) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (hero_id == 0u || last_equip_modified_hero_id_ != hero_id)
        return {};
    return last_equip_modified_item_ids_;
}

bool DotaSessionHub::HasPushedHostPreGameEquip(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lobby_id == 0 || owner_steam_id == 0 || hero_id == 0u)
        return false;
    return pregame_equip_pushed_lobby_id_ == lobby_id &&
           pregame_equip_pushed_owner_steam_id_ == owner_steam_id &&
           pregame_equip_pushed_hero_id_ == hero_id;
}

void DotaSessionHub::MarkHostPreGameEquipPushed(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lobby_id == 0 || owner_steam_id == 0 || hero_id == 0u)
        return;
    pregame_equip_pushed_lobby_id_ = lobby_id;
    pregame_equip_pushed_owner_steam_id_ = owner_steam_id;
    pregame_equip_pushed_hero_id_ = hero_id;
}

bool DotaSessionHub::HasRefreshedHostLocalWearables(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) const noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lobby_id == 0 || owner_steam_id == 0 || hero_id == 0u)
        return false;
    return local_wearables_refreshed_lobby_id_ == lobby_id &&
           local_wearables_refreshed_owner_steam_id_ == owner_steam_id &&
           local_wearables_refreshed_hero_id_ == hero_id;
}

void DotaSessionHub::MarkHostLocalWearablesRefreshed(uint64 lobby_id, uint64 owner_steam_id, uint32 hero_id) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lobby_id == 0 || owner_steam_id == 0 || hero_id == 0u)
        return;
    local_wearables_refreshed_lobby_id_ = lobby_id;
    local_wearables_refreshed_owner_steam_id_ = owner_steam_id;
    local_wearables_refreshed_hero_id_ = hero_id;
}

void DotaSessionHub::ClearHostLocalWearablesRefreshed() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    local_wearables_refreshed_lobby_id_ = 0;
    local_wearables_refreshed_owner_steam_id_ = 0;
    local_wearables_refreshed_hero_id_ = 0;
}

void DotaSessionHub::ClearHostWearableOneShots() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    pregame_equip_pushed_lobby_id_ = 0;
    pregame_equip_pushed_owner_steam_id_ = 0;
    pregame_equip_pushed_hero_id_ = 0;
    local_wearables_refreshed_lobby_id_ = 0;
    local_wearables_refreshed_owner_steam_id_ = 0;
    local_wearables_refreshed_hero_id_ = 0;
}

void DotaSessionHub::ResetAllForTests() noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    shared_lobby_ = DotaLobbyState{};
    lobby_revision_ = 0;
    suppressed_abandon_lobby_id_ = 0;
    pending_normal_signout_after_25_ = false;
    pending_normal_signout_lobby_id_ = 0;
    postgame_channel_ = DotaPostGameChannelState{};
    last_server_hello_ = GBE_DotaServerHelloContext{};
    known_server_private_ip_ = 0;
    verified_remote_connect_ip_ = 0;
    verified_peer_server_ip_ = 0;
    equip_cache_version_ = 0;
    last_broadcast_match_id_ = 0;
    last_equip_modified_hero_id_ = 0;
    last_equip_modified_item_ids_.clear();
    ClearHostWearableOneShots();
    {
        std::lock_guard<std::mutex> vpk_lock(vpk_mutex_);
        vpk_initialized_.store(false, std::memory_order_relaxed);
        vpk_loot_data_ = GBE_DotaLootListData{};
        vpk_schema_cache_ = VpkItemSchemaCache{};
    }
    GBE_dota_reconnect_eligible.store(true);
}

} // namespace dota
} // namespace gbe
