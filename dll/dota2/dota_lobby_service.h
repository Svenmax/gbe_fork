#pragma once

#include "dota2/dota_gc_types.h"

namespace gbe::dota::lobby {

// These operations only change the supplied candidate. The coordinator owns
// matchmaking, committing the candidate and deciding which packets to send.
struct Player {
    uint64 steam_id;
    uint32 account_id;
    std::string name;
};

DotaLobbyState Create(uint64 id, const Player &host, const GBE_DotaPracticeLobbyCreateRequest &request);
bool ApplyDetails(DotaLobbyState &room, const GBE_DotaPracticeLobbyDetailsRequest &request);
void Join(DotaLobbyState &room, const Player &local, const GBE_DotaPracticeLobbyJoinRequest &request,
          const DotaLobbyState *discovered);
void SetSlot(DotaLobbyState &room, const Player &local, const GBE_DotaPracticeLobbySetTeamSlotRequest &request);
uint32 CountPlayers(const DotaLobbyState &room) noexcept;
uint64 FindPlayer(const DotaLobbyState &room, uint32 account_id);
void VacateSlot(DotaLobbyState &room, uint64 steam_id);

} // namespace gbe::dota::lobby
