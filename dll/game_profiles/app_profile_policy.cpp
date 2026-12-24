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
            };
        case kAppIdCsgo:
            return AppRuntimePolicy{
                kAppIdCsgo,
                "csgo",
                /*force_client_logged_on=*/true,
                /*suppress_auth_ticket_cancel_broadcast=*/false,
                /*intercept_p2p_rendezvous_for_lan=*/false,
            };
        default:
            // Preserve legacy behavior when AppID is not yet configured (0) while keeping other games clean.
            return AppRuntimePolicy{
                app_id,
                "generic",
                /*force_client_logged_on=*/(app_id == 0),
                /*suppress_auth_ticket_cancel_broadcast=*/false,
                /*intercept_p2p_rendezvous_for_lan=*/false,
            };
    }
}

} // namespace profiles
} // namespace gbe
