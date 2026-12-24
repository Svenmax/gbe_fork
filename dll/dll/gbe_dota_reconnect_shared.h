#ifndef __INCLUDED_GBE_DOTA_RECONNECT_SHARED_H__
#define __INCLUDED_GBE_DOTA_RECONNECT_SHARED_H__

#include <cstdint>
#include <atomic>
#include <chrono>
#include "diag/gbe_diag_log.h"

// Shared state for Dota 2 LAN reconnect interception.
// Written by steam_game_coordinator.cpp, read by steam_networking_socketsserialized.cpp.

struct GBE_DotaReconnectContext {
    uint64_t server_id;       // lobby server_steamid (AnonGameServer)
    uint32_t game_state;      // lobby game_state (2 = in-game, 3 = post-game)
    char connect[128];        // LAN endpoint e.g. "172.19.60.153:27015"
    uint64_t owner_steam_id;  // lobby owner for GameRichPresenceJoinRequested
};

// Get current Dota lobby reconnect context.
// Returns false if no active lobby or game not started.
bool GBE_GetDotaReconnectContext(GBE_DotaReconnectContext *out);

// Flag indicating player has disconnected (CancelAuthTicket called)
// and is eligible for reconnect interception.
extern std::atomic<bool> GBE_dota_reconnect_eligible;

// Delay (in seconds) applied to SteamNetworkingSocketsCert_t (k_EResultNoConnection)
// while an active Dota 2 LAN match redirect context exists.
// ConnectP2P calls GetCertAsync() BEFORE BAllowDirectConnectToPeer/SendP2PRendezvous;
// delivering Cert failure 3 at 0.0s kills the temporary P2P socket with reason 5001
// (popping up NETWORK_DISCONNECT_UNUSUAL) before GameServerChangeRequested_t(0.0s) can
// switch CHostStateMgr to the LAN UDP endpoint (which permits unsigned certs via IP_AllowWithoutAuth=1).
inline constexpr double GBE_kDotaP2PRedirectCertDelaySec = 0.6;
inline constexpr int64_t GBE_kDotaP2PRedirectRearmCooldownMs = 1500;

struct GBE_DotaP2PRedirectTracker {
    uint64_t last_server_id{0};
    uint32_t last_conn_id{0};
    std::chrono::steady_clock::time_point last_redirect_time{};
};

inline double GBE_ComputeDotaCertAsyncDelaySeconds(bool intercept_policy_enabled) noexcept
{
    if (!intercept_policy_enabled)
        return 0.0;
    GBE_DotaReconnectContext ctx{};
    if (GBE_GetDotaReconnectContext(&ctx) &&
        ctx.server_id != 0 &&
        ctx.connect[0] != '\0') {
        return GBE_kDotaP2PRedirectCertDelaySec;
    }
    return 0.0;
}

inline bool GBE_TryConsumeDotaP2PRedirectAttempt(
    bool intercept_policy_enabled,
    uint64_t remote_steam_id,
    uint32_t connection_id,
    std::chrono::steady_clock::time_point now,
    GBE_DotaP2PRedirectTracker &tracker,
    GBE_DotaReconnectContext *matched_ctx_out,
    bool *matched_server_out = nullptr) noexcept
{
    if (matched_server_out)
        *matched_server_out = false;
    if (!intercept_policy_enabled || remote_steam_id == 0)
        return false;

    GBE_DotaReconnectContext ctx{};
    if (!GBE_GetDotaReconnectContext(&ctx) ||
        remote_steam_id != ctx.server_id ||
        ctx.connect[0] == '\0') {
        return false;
    }

    if (matched_server_out)
        *matched_server_out = true;

    const bool has_prev_redirect = (tracker.last_redirect_time.time_since_epoch().count() != 0);
    const int64_t elapsed_ms = has_prev_redirect
        ? std::chrono::duration_cast<std::chrono::milliseconds>(now - tracker.last_redirect_time).count()
        : GBE_kDotaP2PRedirectRearmCooldownMs;

    // Re-arm for any fresh reconnect click (>= 1.5s after previous redirect, or new server_id),
    // while suppressing duplicate triggers within the same ConnectP2P attempt (e.g. SendP2PRendezvous
    // arriving 3ms after BAllowDirectConnectToPeer).
    if (!has_prev_redirect ||
        ctx.server_id != tracker.last_server_id ||
        elapsed_ms >= GBE_kDotaP2PRedirectRearmCooldownMs) {
        GBE_dota_reconnect_eligible.store(true);
    } else if (connection_id != 0 && tracker.last_conn_id == 0) {
        tracker.last_conn_id = connection_id;
    }

    bool expected = true;
    if (!GBE_dota_reconnect_eligible.compare_exchange_strong(expected, false))
        return false;

    tracker.last_server_id = ctx.server_id;
    tracker.last_conn_id = connection_id;
    tracker.last_redirect_time = now;
    if (matched_ctx_out)
        *matched_ctx_out = ctx;
    return true;
}

// Lightweight debug log for reconnect subsystem
inline void GBE_ReconnectLog(const char *scope, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    ::gbe::diag::LogV(::gbe::diag::Level::Debug, nullptr, nullptr, scope ? scope : "GBE_RECONNECT", fmt, args);
    va_end(args);
}

#endif // __INCLUDED_GBE_DOTA_RECONNECT_SHARED_H__
