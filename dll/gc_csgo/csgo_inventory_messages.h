// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include <csgo/csgo_gcmessages.pb.h>

namespace gbe::csgo {
using namespace gamecoordinator::csgo;

struct SOCacheMessages {
    std::vector<CMsgSOSingleObject> created;
    std::vector<CMsgSOSingleObject> destroyed;
    CMsgSOMultipleObjects updated;
};

struct InventoryChangeMessages {
    SOCacheMessages client;
    bool changed{};

    // client only
    CMsgGCItemCustomizationNotification notification;
};

} // namespace gbe::csgo
