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
#include "dll/base.h"

class Steam_Game_Coordinator;
class Settings;
class Networking;

namespace gbe::tf2 {
// Older games share the legacy item commands as a fallback after profile routing.
void HandleItemMessage(Steam_Game_Coordinator &gc, Settings &settings, Networking &network,
                       uint32 type, const void *data, uint32 size);
}
