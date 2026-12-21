#ifndef GBE_CSGO_GC_COORDINATOR_H
#define GBE_CSGO_GC_COORDINATOR_H

#include "dll/base.h"

class Steam_Game_Coordinator;

namespace gbe {
namespace csgo {

// Modular CS:GO / CS2 (AppID 730) Game Coordinator handler entry point.
// Built atop shared gc_common/gc_wire_envelope & gc_message_router so both Direct
// and Wrapped (5452/5453) GC frames work out of the box.
bool HandleCsgoClientMessage(
    Steam_Game_Coordinator &gc,
    bool is_server,
    uint32 app_id,
    CSteamID local_steam_id,
    uint32 unMsgType,
    const void *pubData,
    uint32 cubData);

} // namespace csgo
} // namespace gbe

#endif // GBE_CSGO_GC_COORDINATOR_H
