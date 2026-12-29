#include "game_profiles/app_profile_policy.h"

namespace gbe {
namespace profiles {

AppRuntimePolicy GetAppRuntimePolicy(uint32_t app_id) noexcept {
    switch (app_id) {
        case kAppIdDota2:
            return AppRuntimePolicy{
                kAppIdDota2,
                "dota2",
                /*force_client_logged_on=*/true,
                /*suppress_auth_ticket_cancel_broadcast=*/true,
                /*intercept_p2p_rendezvous_for_lan=*/true,
                /*enable_netsock_lan_patch=*/true,
                /*enable_dota_binary_patches=*/true,
            };
        case kAppIdCsgo:
            return AppRuntimePolicy{
                kAppIdCsgo,
                "csgo",
                /*force_client_logged_on=*/true,
                /*suppress_auth_ticket_cancel_broadcast=*/false,
                /*intercept_p2p_rendezvous_for_lan=*/false,
                /*enable_netsock_lan_patch=*/true,
                /*enable_dota_binary_patches=*/false,
            };
        default:
            return AppRuntimePolicy{
                app_id,
                "generic",
                /*force_client_logged_on=*/false,
                /*suppress_auth_ticket_cancel_broadcast=*/false,
                /*intercept_p2p_rendezvous_for_lan=*/false,
                /*enable_netsock_lan_patch=*/false,
                /*enable_dota_binary_patches=*/false,
            };
    }
}

} // namespace profiles
} // namespace gbe
