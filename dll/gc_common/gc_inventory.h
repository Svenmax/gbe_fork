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

class Settings;
class Local_Storage;

namespace gbe::gc {

// Storage belongs to one coordinator. The caller serializes access with global_mutex.
class Inventory {
public:
    using Items = std::vector<Econ_Item>;
    struct Request {
        std::chrono::steady_clock::time_point created;
        CSteamID steam_id;
        SteamAPICall_t steam_api_call;
        bool is_gc;
    };

    const Items &Load(Local_Storage &storage, Settings &settings, bool dota);
    void Save(Local_Storage &storage, Settings &settings) const;
    Items &Local() { return items; }
    const Items &Local() const { return items; }
    auto &Remote() { return remote_; }
    const auto &Remote() const { return remote_; }
    void Track(CSteamID user, SteamAPICall_t call, bool is_gc);
    SteamAPICall_t Find(CSteamID user) const;
    bool Complete(CSteamID user, SteamAPICall_t call);
    void Remove(CSteamID user);
    std::vector<Request> Expire();
    void Reset();

private:
    Items items;
    bool items_loaded{};
    std::map<CSteamID, Items> remote_;
    std::vector<Request> requests_;
};

} // namespace gbe::gc
