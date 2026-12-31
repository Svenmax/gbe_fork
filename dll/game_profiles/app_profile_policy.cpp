#include "game_profiles/app_profile_policy.h"
#include "gc_csgo/csgo_gc_coordinator.h"

namespace gbe {
namespace profiles {

AppRuntimePolicy GetAppRuntimePolicy(uint32_t app_id) noexcept {
    if (gbe::csgo::SupportsApp(app_id)) {
        AppRuntimePolicy policy{app_id, "csgo"};
        policy.force_client_logged_on = true;
        // Leave existing networking policy unchanged for both applications.
        policy.enable_netsock_lan_patch = app_id == kAppIdCsgo;
        return policy;
    }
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
