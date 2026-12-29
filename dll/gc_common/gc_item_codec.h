/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#pragma once
#include "dll/econ_item.h"

namespace gbe::gc {
struct ItemPacket {
    uint32 type;
    std::string body;
};

// Capture the negotiated wire format for one operation. No queue or storage access.
struct ItemCodec {
    CSteamID client_id;
    uint32 app_id;
    int gc_version;
    bool is_portal2;
    bool include_equip_flags;

    static std::string LegacyHeader(JobID_t target_job = k_GIDNil, JobID_t source_job = k_GIDNil);
    std::string ProtoHeader(uint32 msg_type, JobID_t target_job = k_GIDNil, JobID_t source_job = k_GIDNil) const;
    std::string LegacyItem(const Econ_Item &item, CSteamID steam_id) const;
    std::string ProtoItem(const Econ_Item &item, CSteamID steam_id) const;
    ItemPacket ClientWelcome() const;
    ItemPacket ServerWelcome() const;
    ItemPacket ItemsReceived(CSteamID steam_id, const std::vector<Econ_Item> &items) const;
    ItemPacket ItemsRemoved(CSteamID steam_id) const;
    ItemPacket ItemUpdated(CSteamID steam_id, const Econ_Item &item) const;
    ItemPacket ItemDeleted(CSteamID steam_id, uint64 item_id) const;
    ItemPacket RespawnRequest(CSteamID steam_id) const;
};
} // namespace gbe::gc
