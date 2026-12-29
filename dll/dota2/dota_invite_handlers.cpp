// Steam and GC lobby invitations.
#include "dota2/dota_gc_coordinator.h"
#include "dota2/dota_lobby_kv.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include <dota/dota_gcmessages.pb.h>

namespace gbe {
namespace dota {

bool DotaGcCoordinator::HandleInviteToLobbyRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaInviteToLobbyRequest request{};
    if (!GBE_ParseDotaInviteToLobbyBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    const DotaLobbyState lobby = CurrentLobby();
    const uint64 dota_lobby_id = lobby.lobby_id;
    const CSteamID generic_lobby_id((uint64)lobby.generic_lobby_id);

    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking && generic_lobby_id.IsLobby() && request.steam_id != 0) {
        (void)steam_client->steam_matchmaking->SendLobbySnapshotToUserForDotaInvite(generic_lobby_id, CSteamID((uint64)request.steam_id));
        (void)steam_client->steam_matchmaking->InviteUserToLobby(generic_lobby_id, CSteamID((uint64)request.steam_id));
    }

    std::string response_4502;
    if (!GBE_BuildDotaInvitationCreatedPayload(dota_lobby_id, request.steam_id, false, response_4502))
        return true;

    SendGcPacket(delivery, GBE_kGCInvitationCreated, response_4502);
    return true;
}

bool DotaGcCoordinator::HandleLobbyInviteResponseRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaLobbyInviteResponseRequest request{};
    if (!GBE_ParseDotaLobbyInviteResponseBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request))
        return true;

    CSteamID matched_generic_lobby_id = k_steamIDNil;
    DotaLobbyState matched_lobby{};
    bool matched_generic_lobby = request.has_lobby_id && request.lobby_id != 0 &&
        FindGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept");

    Steam_Client *steam_client = get_steam_client();
    if (!matched_generic_lobby && steam_client && steam_client->steam_matchmaking && request.has_lobby_id && request.lobby_id != 0) {
        matched_generic_lobby_id = steam_client->steam_matchmaking->FindLobbyByDotaLobbyIdForInvite(
            request.lobby_id,
            GBE_kDotaGenericLobbyMarkerKey,
            GBE_kDotaGenericLobbyMarkerValue,
            GBE_kDotaGenericLobbyDotaLobbyIdKey);
        if (matched_generic_lobby_id.IsLobby()) {
            steam_client->steam_matchmaking->JoinLobby(matched_generic_lobby_id);
            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
            matched_generic_lobby = FindGenericLobbyByDotaLobbyId(request.lobby_id, matched_generic_lobby_id, &matched_lobby, "4513_invite_accept_local_find");
        }
    }

    auto send_invite_cleanup = [&]() {
        std::string response_remove_2011;
        if (request.has_lobby_id && request.lobby_id != 0 &&
            GBE_BuildDotaRemoveLobbyInvitePayload(request.lobby_id, LocalSteamId64(), response_remove_2011)) {
            SendGcPacket(delivery, GBE_kDotaPracticeLobbyDetailsUpdate, response_remove_2011);
        }

        std::string response_25;
        if (GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(4u, LocalSteamId64(), response_25)) {
            SendGcPacket(delivery, GBE_kDotaCacheUnsubscribed, response_25);
        }
    };

    if (request.has_accept && !request.accept) {
        send_invite_cleanup();
        return true;
    }

    std::string join_body;
    if (request.has_lobby_id)
        GBE_AppendProtoVarIntField(join_body, 1u, request.lobby_id);

    if (!HandlePracticeLobbyJoinRequest(join_body, delivery, false, 0u, false))
        return false;

    send_invite_cleanup();
    return true;
}

bool DotaGcCoordinator::HandleFriendMessage(Common_Message *msg)
{
    if (!msg || !msg->has_friend_messages() || msg->friend_messages().type() != Friend_Messages::LOBBY_INVITE)
        return false;

    CSteamID generic_lobby_id((uint64)msg->friend_messages().lobby_id());
    if (!generic_lobby_id.IsLobby())
        return false;

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_matchmaking)
        return false;

    steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();

    Lobby room;
    if (!steam_client->steam_matchmaking->GetLobbySnapshot(generic_lobby_id, room) || !lan::IsPracticeRoom(room))
        return false;

    DotaLobbyState snapshot{};
    const lan::Context context{LocalSteamId64(), LocalPlayerName(), false, {}};
    if (!lan::Discover(room, context, snapshot))
        return true;
    const uint64 inviter = msg->source_id() ? msg->source_id() : snapshot.owner_steam_id;
    std::string inviter_name = snapshot.owner_name;
    for (const auto &member : snapshot.members) {
        if (member.steam_id == inviter && !member.name.empty())
            inviter_name = member.name;
    }

    std::vector<std::pair<uint64, std::string>> invite_members{{inviter, inviter_name}};
    for (const auto &member : snapshot.members) {
        if (member.steam_id && member.steam_id != inviter)
            invite_members.emplace_back(member.steam_id, member.name.empty() ? "Lobby Host" : member.name);
    }

    std::string invite_24;
    if (GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
            snapshot.lobby_id, inviter, context.local_id, inviter_name, invite_members, invite_24)) {
        host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, invite_24);
    }
    return true;
}

bool DotaGcCoordinator::HandleNetworkLobbyInviteMessage(Common_Message *msg)
{
    if (!msg || !msg->has_steam_messages() || msg->steam_messages().type() != Steam_Messages::FRIEND_CHAT)
        return false;

    const std::string &message = msg->steam_messages().message();
    if (!GBE_IsDotaLobbyInviteCacheSubscribedPayload(message))
        return false;

    host_.push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, message);
    return true;
}

} // namespace dota
} // namespace gbe
