#include "dota2/dota_session_hub.h"
#include "dll/gbe_dota_reconnect_shared.h"
#include "diag/gbe_diag_log.h"

#include <chrono>
#include <cstring>

std::atomic<bool> GBE_dota_reconnect_eligible{true};

bool GBE_GetDotaReconnectContext(GBE_DotaReconnectContext *out) {
    if (!out)
        return false;

    const GBE_SharedDotaLobbyState &shared = gbe::dota::GetDotaSessionHub().shared_lobby();
    if (!shared.valid || !shared.active)
        return false;
    if (shared.game_state < 2u)
        return false;
    if (shared.connect.empty())
        return false;
    if (shared.server_id == 0)
        return false;

    out->server_id = shared.server_id;
    out->game_state = shared.game_state;
    std::strncpy(out->connect, shared.connect.c_str(), sizeof(out->connect) - 1);
    out->connect[sizeof(out->connect) - 1] = '\0';
    out->owner_steam_id = shared.owner_steam_id;
    return true;
}

namespace gbe {
namespace dota {

namespace {

const char *RoleLabel(bool is_server) noexcept {
    return is_server ? "SERVER_GC" : "CLIENT_GC";
}

} // namespace

DotaSessionHub &GetDotaSessionHub() noexcept {
    static DotaSessionHub s_hub;
    return s_hub;
}

void DotaSessionHub::PublishSharedLobby(
    const GBE_SharedDotaLobbyState &candidate,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    const GBE_SharedDotaLobbyState prev = shared_lobby_;
    GBE_SharedDotaLobbyState next = candidate;
    next.valid = true;

    // Preserve monotonic state/game_state/server_id when Client GC publishes onto the same active lobby.
    if (!is_server && prev.valid && prev.lobby_id != 0 && prev.lobby_id == next.lobby_id) {
        if (prev.state > next.state)
            next.state = prev.state;
        if (prev.game_state > next.game_state)
            next.game_state = prev.game_state;
        if (next.server_id == 0 && prev.server_id != 0)
            next.server_id = prev.server_id;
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

    if (fsm_changed) {
        GBE_DIAG_INST(
            ::gbe::diag::Level::Info,
            RoleLabel(is_server),
            gc_inst,
            "LOBBY_FSM",
            "transition lobby=%llu->%llu active:%u->%u state:%u->%u game_state:%u->%u phase:%s->%s server:0x%llx->0x%llx connect='%s' reason=%s",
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
            reason ? reason : "unknown");
    }
}

void DotaSessionHub::UpdateSharedLobbyEndpoint(
    uint64 lobby_id,
    const std::string *new_connect,
    const uint64 *new_server_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
    if (!shared_lobby_.valid || shared_lobby_.lobby_id != lobby_id)
        return;

    bool changed = false;
    if (new_connect && shared_lobby_.connect != *new_connect) {
        shared_lobby_.connect = *new_connect;
        changed = true;
    }
    if (new_server_id && shared_lobby_.server_id != *new_server_id) {
        shared_lobby_.server_id = *new_server_id;
        changed = true;
    }

    if (changed) {
        GBE_DIAG_INST(
            ::gbe::diag::Level::Info,
            RoleLabel(is_server),
            gc_inst,
            "LOBBY_FSM",
            "endpoint_update lobby=%llu server=0x%llx connect='%s' reason=%s",
            static_cast<unsigned long long>(lobby_id),
            static_cast<unsigned long long>(shared_lobby_.server_id),
            shared_lobby_.connect.c_str(),
            reason ? reason : "unknown");
    }
}

void DotaSessionHub::ResetSharedLobby(
    const char *reason,
    bool is_server,
    const void *gc_inst) {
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
    shared_lobby_ = GBE_SharedDotaLobbyState{};
}

void DotaSessionHub::ArmNormalSignoutAfter25(
    uint64 lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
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

bool DotaSessionHub::ConsumeNormalSignoutAfter25(
    uint64 *out_lobby_id,
    const char *reason,
    bool is_server,
    const void *gc_inst) {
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
    pending_normal_signout_after_25_ = false;
    pending_normal_signout_lobby_id_ = 0;
}

uint64 DotaSessionHub::NextEquipCacheVersion() noexcept {
    if (equip_cache_version_ == 0) {
        equip_cache_version_ = static_cast<uint64>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
    }
    return ++equip_cache_version_;
}

void DotaSessionHub::ResetAllForTests() noexcept {
    shared_lobby_ = GBE_SharedDotaLobbyState{};
    pending_normal_signout_after_25_ = false;
    pending_normal_signout_lobby_id_ = 0;
    last_server_hello_ = GBE_DotaServerHelloContext{};
    equip_cache_version_ = 0;
    last_broadcast_match_id_ = 0;
    vpk_loot_data_ = GBE_DotaLootListData{};
    vpk_schema_cache_ = VpkItemSchemaCache{};
    GBE_dota_reconnect_eligible.store(true);
}

} // namespace dota
} // namespace gbe
