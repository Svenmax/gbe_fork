#ifndef GBE_APP_PROFILE_POLICY_H
#define GBE_APP_PROFILE_POLICY_H

#include <cstdint>

namespace gbe {
namespace profiles {

inline constexpr uint32_t kAppIdTf2   = 440u;
inline constexpr uint32_t kAppIdDota2 = 570u;
inline constexpr uint32_t kAppIdCsgo  = 730u;

struct AppRuntimePolicy {
    uint32_t app_id{0};
    const char *name{"generic"};
    // Force Steam_User::BLoggedOn / BConnected / GetLogonState to report online even in LAN mode
    // (required by Source / Source 2 GC clients such as Dota 2 and CS:GO/CS2).
    bool force_client_logged_on{false};
    // Suppress broadcasting Auth_Ticket::CANCEL over LAN on disconnect so reconnects don't trigger VAC kicks.
    bool suppress_auth_ticket_cancel_broadcast{false};
    // Intercept SteamNetworkingSocketsSerialized::SendP2PRendezvous for LAN direct-IP fallback.
    bool intercept_p2p_rendezvous_for_lan{false};
    // Enable Valve standalone SteamNetworkingSockets LAN auth config/patch supervisor.
    bool enable_netsock_lan_patch{false};
    // Enable Dota 2 specific client VAC secure flag & engine2 HLTV relay binary patches.
    bool enable_dota_binary_patches{false};
};

// Retrieve runtime policy for a given Steam AppID (centralizes game-specific quirks instead of scattering app_id checks).
AppRuntimePolicy GetAppRuntimePolicy(uint32_t app_id) noexcept;

} // namespace profiles
} // namespace gbe

#endif // GBE_APP_PROFILE_POLICY_H
