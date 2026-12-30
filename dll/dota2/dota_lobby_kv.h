#ifndef GBE_DOTA_LOBBY_KV_H
#define GBE_DOTA_LOBBY_KV_H

#include "dota2/dota_session_state.h"

#include <unordered_map>
#include <utility>

class Lobby;

namespace gbe::dota::lan {

// All external reads are complete before a snapshot is merged into the session.
struct Context {
    uint64 local_id{};
    std::string local_name;
    bool owns_lobby{};
    std::unordered_map<uint64, std::string> friend_names;
};

struct SyncActions {
    bool publish_member{};
    bool adopted_owner{};
    bool suppressed_owner{};
};

using Fields = std::vector<std::pair<const char *, std::string>>;
Fields EncodeRoom(const DotaLobbyState &lobby);
Fields EncodeMember(const GBE_DotaLobbyMemberState &member);

bool IsPracticeRoom(const Lobby &room);
uint64 PracticeLobbyId(const Lobby &room);
bool Discover(const Lobby &room, const Context &context, DotaLobbyState &lobby);
bool Refresh(const Lobby &room, const Context &context, DotaLobbyState &lobby, SyncActions &actions);

struct Changes {
    bool owner;
    bool settings;
    bool runtime;
    bool members;

    Changes(const DotaLobbyState &before, const DotaLobbyState &after);
    bool any() const noexcept { return owner || settings || runtime || members; }
};

} // namespace gbe::dota::lan
#endif
