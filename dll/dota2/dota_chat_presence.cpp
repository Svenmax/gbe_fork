/* Dota 2 Chat Channels, Broadcast Slots, Rich Presence & Direct Connect Lifecycle */

#include "dota2/dota_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace gbe {
namespace dota {

bool DotaGcCoordinator::HandleJoinChatChannelRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7009 because no local lobby is active");
        return true;
    }

    GBE_DotaJoinChatChannelRequest request{};
    if (!GBE_ParseDotaJoinChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7009 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    const DotaLobbyState updated_lobby = MutateAuthoritativeLobby("7009_join_chat", [&](DotaLobbyState &s) {
        s.has_chat_channel = true;
        if (s.chat_channel_id == 0)
            s.chat_channel_id = GBE_GenerateDotaChatChannelId();
        s.chat_channel_name = request.channel_name;
        s.chat_channel_type = request.has_channel_type ? request.channel_type : 3u;
    });

    if (updated_lobby.generic_lobby_id != 0) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking)
            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
    }

    DotaLobbyState lobby_snapshot{};
    if (!CaptureCurrentLobbyState("7009_join_chat", lobby_snapshot))
        lobby_snapshot = CurrentLobby();

    std::string response_7010;
    if (!GBE_BuildDotaJoinChatChannelResponsePayload(
            LocalSteamId64(),
            lobby_snapshot.generic_lobby_id,
            lobby_snapshot.chat_channel_id,
            lobby_snapshot.chat_channel_name,
            LocalPlayerName(),
            lobby_snapshot.members,
            lobby_snapshot.owner_steam_id,
            lobby_snapshot.owner_name,
            lobby_snapshot.chat_channel_type,
            response_7010)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7010 payload for LobbyID=%llu",
                        static_cast<unsigned long long>(lobby_snapshot.lobby_id));
        return true;
    }

    if (!SendGcPacket(delivery, GBE_kDotaJoinChatChannelResponse, response_7010))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel joined. name=%s channel_id=%llu channel_type=%u members=%zu wrapped=%d",
        lobby_snapshot.chat_channel_name.c_str(),
        static_cast<unsigned long long>(lobby_snapshot.chat_channel_id),
        lobby_snapshot.chat_channel_type,
        lobby_snapshot.members.size(),
        delivery.wrapped ? 1 : 0);
    return true;
}

bool DotaGcCoordinator::HandleChatMessageRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7273 because no local lobby is active");
        return true;
    }

    GBE_DotaChatMessageRequest request{};
    if (!GBE_ParseDotaChatMessageBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7273 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    const uint64 channel_id = request.has_channel_id ? request.channel_id : lobby.chat_channel_id;
    const uint32 account_id = request.has_account_id ? request.account_id : LocalAccountId();
    const std::string persona_name = request.has_persona_name ? request.persona_name : LocalPlayerName();

    std::string chat_7273;
    if (!GBE_BuildDotaChatMessagePayload(request_body, request, channel_id, account_id, persona_name, chat_7273)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7273 chat payload channel_id=%llu",
                        static_cast<unsigned long long>(channel_id));
        return true;
    }

    if (network_ && lobby.generic_lobby_id != 0) {
        auto steam_message = new Steam_Messages();
        steam_message->set_type(Steam_Messages::FRIEND_CHAT);
        steam_message->set_message(chat_7273);

        Common_Message msg{};
        msg.set_source_id(LocalSteamId64());
        msg.set_allocated_steam_messages(steam_message);
        network_->sendToAll(&msg, true);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat message relayed. channel_id=%llu account_id=%u persona=%s text_size=%zu wrapped=%d local_echo=0",
        static_cast<unsigned long long>(channel_id),
        account_id,
        persona_name.c_str(),
        request.text.size(),
        delivery.wrapped ? 1 : 0);
    return true;
}

bool DotaGcCoordinator::HandleNetworkChatMessage(Common_Message *msg)
{
    if (is_server_ || !msg || !msg->has_steam_messages())
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return false;

    if (msg->steam_messages().type() != Steam_Messages::FRIEND_CHAT)
        return false;

    const std::string &message = msg->steam_messages().message();
    if (message.size() < 8u)
        return false;

    uint32 inner_emsg = 0;
    std::memcpy(&inner_emsg, message.data(), sizeof(inner_emsg));
    if (GBE_GC_MaskedEMsg(inner_emsg) != GBE_kDotaChatMessage)
        return false;

    const size_t body_offset = 8u;
    if (message.size() <= body_offset)
        return false;

    GBE_DotaChatMessageRequest request{};
    if (!GBE_ParseDotaChatMessageBody(
            reinterpret_cast<const uint8 *>(message.data() + body_offset),
            message.size() - body_offset,
            request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Ignoring malformed network 7273 chat source=%llu size=%zu",
            static_cast<unsigned long long>(msg->source_id()),
            message.size());
        return true;
    }

    std::string local_channel_body;
    if (!GBE_RewriteProtoVarIntFields(
            message.substr(body_offset),
            { 2u },
            lobby.chat_channel_id,
            local_channel_body))
        return false;

    std::string sender_name;
    const uint64 sender_steam_id = msg->source_id();
    uint32 sender_account_id = request.has_account_id ? request.account_id : 0u;
    if (sender_account_id == 0u && sender_steam_id != 0ull)
        sender_account_id = CSteamID((uint64)sender_steam_id).GetAccountID();
    if (!request.has_persona_name) {
        if (sender_steam_id == LocalSteamId64()) {
            sender_name = LocalPlayerName();
        } else {
            Steam_Client *steam_client = get_steam_client();
            if (steam_client && steam_client->steam_matchmaking && lobby.generic_lobby_id != 0ull) {
                CSteamID generic_lobby((uint64)lobby.generic_lobby_id);
                CSteamID sender_id((uint64)sender_steam_id);
                if (generic_lobby.IsLobby() && sender_id.IsValid()) {
                    const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(
                        generic_lobby, sender_id, GBE_kDotaGenericLobbyMemberNameKey);
                    if (generic_name && generic_name[0] != '\0')
                        sender_name = std::string(generic_name);
                }
            }

            for (const GBE_DotaLobbyMemberState &member : lobby.members) {
                if (!sender_name.empty())
                    break;
                if (member.steam_id != sender_steam_id && member.account_id != sender_account_id)
                    continue;

                CSteamID sender_id((uint64)(member.steam_id != 0ull ? member.steam_id : sender_steam_id));
                if (steam_client && steam_client->steam_friends) {
                    const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(sender_id);
                    if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                        sender_name = std::string(friend_name);
                }
                if (sender_name.empty() && !member.name.empty())
                    sender_name = member.name;
                break;
            }
        }

        if (!sender_name.empty())
            GBE_AppendProtoBytesField(local_channel_body, 3u, sender_name);
    }

    std::string local_channel_message;
    if (!GBE_BuildDotaZeroHeaderPayload(GBE_kDotaChatMessage, local_channel_body, local_channel_message))
        return false;

    host_.push_incoming_immediate(GBE_kDotaChatMessage | GBE_kProtoMask, local_channel_message);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Received network 7273 chat source=%llu size=%zu account_id=%u remote_channel=%llu local_channel=%llu text_size=%zu persona=%s",
        static_cast<unsigned long long>(msg->source_id()),
        message.size(),
        sender_account_id,
        static_cast<unsigned long long>(request.channel_id),
        static_cast<unsigned long long>(lobby.chat_channel_id),
        request.text.size(),
        (request.has_persona_name ? request.persona_name : sender_name).c_str());
    return true;
}

bool DotaGcCoordinator::HandleLeaveChatChannelRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    GBE_DotaLeaveChatChannelRequest request{};
    if (!GBE_ParseDotaLeaveChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7272 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    const uint64 steam_id = LocalSteamId64();
    const DotaLobbyState lobby = CurrentLobby();
    const DotaPostGameChannelState postgame_ch = GetDotaSessionHub().GetPostGameChannel();

    // Post-signout closing 7272 sequence after normal 7004/25 reset the active lobby
    if ((!lobby.active || !lobby.has_chat_channel) && postgame_ch.active && postgame_ch.chat_channel_id != 0) {
        const uint64 channel_id = request.channel_id != 0 ? request.channel_id : postgame_ch.chat_channel_id;
        if (channel_id != postgame_ch.chat_channel_id) {
            std::string response_7010_postgame;
            if (GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
                    steam_id,
                    postgame_ch.chat_channel_id,
                    postgame_ch.chat_channel_name,
                    LocalPlayerName(),
                    response_7010_postgame)) {
                SendGcPacket(delivery, GBE_kDotaJoinChatChannelResponse, response_7010_postgame);
            }

            std::string response_7014;
            if (GBE_BuildDotaOtherLeftChannelPayload(channel_id, steam_id, response_7014)) {
                SendGcPacket(delivery, GBE_kDotaOtherLeftChannel, response_7014);
            }
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Handled legacy pre-game 7272 after signout finalize. request_channel=%llu postgame_channel=%llu lobby_id=%llu wrapped=%d",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(postgame_ch.chat_channel_id),
                static_cast<unsigned long long>(postgame_ch.lobby_id),
                delivery.wrapped ? 1 : 0);
            return true;
        }

        std::string response_7014;
        if (GBE_BuildDotaOtherLeftChannelPayload(channel_id, steam_id, response_7014)) {
            SendGcPacket(delivery, GBE_kDotaOtherLeftChannel, response_7014);
        }
        UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);
        LeaveGenericLobby(postgame_ch.generic_lobby_id);
        GetDotaSessionHub().ClearPostGameChannel();
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Closed postgame chat channel after signout finalize. channel=%llu lobby_id=%llu wrapped=%d",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(postgame_ch.lobby_id),
            delivery.wrapped ? 1 : 0);
        return true;
    }

    const uint64 local_channel_id = lobby.chat_channel_id;
    const uint64 channel_id = request.channel_id != 0 ? request.channel_id : local_channel_id;
    const uint64 lobby_id = lobby.lobby_id;
    const uint64 pre_postgame_channel_id = lobby.abandon_pre_postgame_chat_channel_id;
    const bool leaving_postgame_channel =
        lobby.abandon_postgame_active &&
        lobby.has_chat_channel &&
        local_channel_id != 0 &&
        lobby.chat_channel_type == 18u;
    const bool matches_current_postgame_channel = channel_id == local_channel_id;
    const bool matches_pre_postgame_channel = pre_postgame_channel_id != 0 && channel_id == pre_postgame_channel_id;

    if (!lobby.active || !lobby.has_chat_channel) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Replying 7014 for stale 7272 after lobby reset without restoring lobby state. request_channel=%llu active=%u has_chat=%u local_channel=%llu",
            static_cast<unsigned long long>(channel_id),
            lobby.active ? 1u : 0u,
            lobby.has_chat_channel ? 1u : 0u,
            static_cast<unsigned long long>(local_channel_id));

        if (channel_id == 0) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring stale 7272 after lobby reset because no request channel is available");
            return true;
        }

        std::string stale_response_7014;
        if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, steam_id, stale_response_7014)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building stale 7014 payload for channel=%llu",
                            static_cast<unsigned long long>(channel_id));
            return true;
        }

        SendGcPacket(delivery, GBE_kDotaOtherLeftChannel, stale_response_7014);
        return true;
    }

    if (channel_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7272 because no chat channel is active");
        return true;
    }

    const bool leaving_non_current_channel_during_abandon =
        leaving_postgame_channel &&
        !matches_current_postgame_channel &&
        matches_pre_postgame_channel;
    const bool leaving_legacy_channel_after_signout =
        leaving_postgame_channel &&
        !matches_current_postgame_channel &&
        pre_postgame_channel_id == 0;

    if (leaving_legacy_channel_after_signout) {
        std::string response_7010_postgame;
        if (GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
                steam_id,
                local_channel_id,
                lobby.chat_channel_name,
                LocalPlayerName(),
                response_7010_postgame)) {
            SendGcPacket(delivery, GBE_kDotaJoinChatChannelResponse, response_7010_postgame);
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Queued postgame 7010 after normal signout legacy 7272 request_channel=%llu post_channel=%llu lobby_id=%llu",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(lobby_id));
        } else {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building postgame 7010 after signout channel=%llu",
                            static_cast<unsigned long long>(channel_id));
        }
    }

    if (leaving_non_current_channel_during_abandon) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Handling pre-postgame 7272 during abandon teardown (replying 7014, reset after retrieval). request_channel=%llu current_postgame_channel=%llu pre_postgame_channel=%llu matched_pre=%u lobby_id=%llu",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(local_channel_id),
            static_cast<unsigned long long>(pre_postgame_channel_id),
            matches_pre_postgame_channel ? 1u : 0u,
            static_cast<unsigned long long>(lobby_id));
    }

    std::string response_7014;
    if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, steam_id, response_7014)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7014 payload for channel=%llu",
                        static_cast<unsigned long long>(channel_id));
        return true;
    }

    std::function<void()> on_retrieved;
    if (leaving_non_current_channel_during_abandon) {
        on_retrieved = [this, lobby_id] {
            FinalizeAbandonAfterOtherLeftChannel(lobby_id, "7014_pre_postgame_retrieved");
        };
    }
    if (!SendGcPacket(delivery, GBE_kDotaOtherLeftChannel, response_7014, std::move(on_retrieved)))
        return true;

    if (leaving_postgame_channel) {
        if (!matches_current_postgame_channel) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Handled non-current 7272 during postgame teardown. request_channel=%llu local_channel=%llu pre_postgame_channel=%llu",
                static_cast<unsigned long long>(request.channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(pre_postgame_channel_id));
            return true;
        }

        UpdatePracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);

        MutateAuthoritativeLobby("7272_leave_postgame_chat", [](DotaLobbyState &s) {
            s.has_chat_channel = false;
            s.chat_channel_id = 0;
            s.chat_channel_name.clear();
            s.chat_channel_type = 0;
            s.abandon_pre_postgame_chat_channel_id = 0;
        });

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Deferred full lobby reset after postgame 7272 to avoid racing disconnect teardown LobbyID=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            static_cast<unsigned long long>(lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.match_id),
            static_cast<unsigned long long>(lobby.server_id));
    } else {
        const bool request_matches_local = (channel_id == local_channel_id);
        if (!request_matches_local) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Ignoring stale 7272 for non-current channel; preserving current chat state. request_channel=%llu local_channel=%llu lobby_id=%llu state=%u game_state=%u",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(lobby_id),
                lobby.state,
                lobby.game_state);
            return true;
        }

        MutateAuthoritativeLobby("7272_leave_chat", [](DotaLobbyState &s) {
            s.has_chat_channel = false;
            s.chat_channel_id = 0;
            s.chat_channel_name.clear();
            s.chat_channel_type = 0;
        });
    }

    (void)MaybeHandlePracticeLobbyKicked("7272_leave_chat");

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel left. channel=%llu wrapped=%d",
        static_cast<unsigned long long>(channel_id),
        delivery.wrapped ? 1 : 0);
    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbyJoinBroadcastChannelRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery,
    bool has_request_job,
    uint64 request_job_id)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7149 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7149 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    const DotaLobbyState updated = MutateAuthoritativeLobby("7149_join_broadcast", [&](DotaLobbyState &s) {
        s.has_broadcast_channel = true;
        s.broadcast_channel_id = request.channel;
        s.broadcast_country_code = request.has_country_code ? request.country_code : std::string();
        s.broadcast_description = request.has_description ? request.description : std::string();
        s.broadcast_language_code = request.has_language_code ? request.language_code : std::string();
    });

    if (!SendPracticeLobbyDetailsUpdate(delivery, "7149"))
        return true;

    if (has_request_job) {
        std::string response_7055;
        if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for 7149 LobbyID=%llu",
                            static_cast<unsigned long long>(updated.lobby_id));
            return true;
        }
        if (!SendGcPacket(delivery, GBE_kDotaPracticeLobbyResponse, response_7055))
            return true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel joined. channel=%u country=%s description=%s language=%s",
        updated.broadcast_channel_id,
        updated.broadcast_country_code.c_str(),
        updated.broadcast_description.c_str(),
        updated.broadcast_language_code.c_str());
    return true;
}

bool DotaGcCoordinator::HandleLobbyUpdateBroadcastChannelInfoRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7367 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7367 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    const DotaLobbyState updated = MutateAuthoritativeLobby("7367_update_broadcast", [&](DotaLobbyState &s) {
        s.has_broadcast_channel = true;
        s.broadcast_channel_id = request.channel;
        if (request.has_country_code)
            s.broadcast_country_code = request.country_code;
        if (request.has_description)
            s.broadcast_description = request.description;
        if (request.has_language_code)
            s.broadcast_language_code = request.language_code;
    });

    if (!SendPracticeLobbyDetailsUpdate(delivery, "7367"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel info updated. channel=%u country=%s description=%s language=%s",
        updated.broadcast_channel_id,
        updated.broadcast_country_code.c_str(),
        updated.broadcast_description.c_str(),
        updated.broadcast_language_code.c_str());
    return true;
}

bool DotaGcCoordinator::HandlePracticeLobbyCloseBroadcastChannelRequest(
    const std::string &request_body,
    const gc::GcDeliveryContext &delivery)
{
    const DotaLobbyState initial_lobby = CurrentLobby();
    if (!initial_lobby.active || initial_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 8054 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 8054 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str());
        return true;
    }

    MutateAuthoritativeLobby("8054_close_broadcast", [&](DotaLobbyState &s) {
        s.has_broadcast_channel = false;
        s.broadcast_channel_id = request.channel;
        s.broadcast_country_code.clear();
        s.broadcast_description.clear();
        s.broadcast_language_code.clear();
    });

    if (!SendPracticeLobbyDetailsUpdate(delivery, "8054"))
        return true;

    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Broadcast channel closed. channel=%u", request.channel);
    return true;
}

void DotaGcCoordinator::ResetPracticeLobbyLaunchPeripheralState()
{
    last_direct_connect_callback_signature_.clear();
}

bool DotaGcCoordinator::ShouldTrackPracticeLobbyLateSteamChain() const
{
    const DotaLobbyState lobby = CurrentLobby();
    return lobby.active && lobby.lobby_id != 0;
}

void DotaGcCoordinator::UpdatePracticeLobbyLaunchRichPresence(
    const char *status,
    const char *lobby_state,
    bool include_party,
    bool include_lobby)
{
    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    const DotaLobbyState lobby = CurrentLobby();
    char lobby_value[512] = {};
    if (include_lobby) {
        std::string safe_room_name;
        safe_room_name.reserve(lobby.room_name.size());
        for (char ch : lobby.room_name) {
            if (ch == '"' || ch == '\\' || ch == '\r' || ch == '\n')
                safe_room_name.push_back(' ');
            else
                safe_room_name.push_back(ch);
        }
        uint32 member_count = 0u;
        bool has_owner = false;
        for (const auto &m : lobby.members) {
            if (m.steam_id == 0ull)
                continue;
            ++member_count;
            if (m.steam_id == lobby.owner_steam_id)
                has_owner = true;
        }
        if (!has_owner && lobby.owner_steam_id != 0ull)
            ++member_count;
        if (member_count == 0u)
            member_count = 1u;

        std::snprintf(
            lobby_value,
            sizeof(lobby_value),
            "lobby_id: %llu lobby_state: %s game_mode: DOTA_GAMEMODE_AP member_count: %u max_member_count: 10 name: \"%s\" lobby_type: 1",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby_state ? lobby_state : "SERVERSETUP",
            member_count,
            safe_room_name.c_str());
    }

    steam_client->steam_friends->SetRichPresence("status", status ? status : "");
    steam_client->steam_friends->SetRichPresence("steam_display", status ? status : "");
    steam_client->steam_friends->SetRichPresence("num_params", "0");
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        std::snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, "1");
    }
    const std::string direct_connect_endpoint = include_party
        ? GBE_GetDotaPracticeLobbyFirstConnectEndpoint(lobby.connect)
        : std::string();
    if (!direct_connect_endpoint.empty()) {
        const std::string connect_command = std::string("+connect ") + direct_connect_endpoint;
        steam_client->steam_friends->SetRichPresence("connect", connect_command.c_str());
    } else {
        steam_client->steam_friends->SetRichPresence("connect", nullptr);
    }
    if (include_lobby) {
        steam_client->steam_friends->SetRichPresence("lobby", lobby_value);
    } else {
        steam_client->steam_friends->SetRichPresence("lobby", nullptr);
    }
    if (include_party) {
        steam_client->steam_friends->SetRichPresence("party", "party_state: IN_MATCH");
    } else {
        steam_client->steam_friends->SetRichPresence("party", nullptr);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "updated local launch rich presence status=%s lobby_state=%s include_party=%u include_lobby=%u lobby_id=%llu connect=%s",
        status ? status : "",
        lobby_state ? lobby_state : "",
        include_party ? 1u : 0u,
        include_lobby ? 1u : 0u,
        static_cast<unsigned long long>(lobby.lobby_id),
        direct_connect_endpoint.c_str());
}

void DotaGcCoordinator::ClearPracticeLobbyLaunchRichPresence()
{
    last_launch_persona_signature_.clear();
    last_direct_connect_callback_signature_.clear();

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    steam_client->steam_friends->SetRichPresence("status", nullptr);
    steam_client->steam_friends->SetRichPresence("steam_display", nullptr);
    steam_client->steam_friends->SetRichPresence("num_params", nullptr);
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        std::snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, nullptr);
    }
    steam_client->steam_friends->SetRichPresence("connect", nullptr);
    steam_client->steam_friends->SetRichPresence("lobby", nullptr);
    steam_client->steam_friends->SetRichPresence("party", nullptr);
}

void DotaGcCoordinator::MaybeQueuePracticeLobbyDirectConnectCallback(const char *reason)
{
    if (is_server_ || !callbacks_)
        return;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0 || !lobby.lan)
        return;

    if (lobby.state != 2u || lobby.match_id == 0)
        return;

    const std::string endpoint = GBE_GetDotaPracticeLobbyFirstConnectEndpoint(lobby.connect);
    const uint32 endpoint_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(endpoint);
    if (endpoint.empty() || endpoint_ip == 0u)
        return;

    const uint64 local_steam_id = LocalSteamId64();
    const uint64 owner_steam_id = lobby.owner_steam_id != 0 ? lobby.owner_steam_id : GetLobbyOwnerSteamId();
    if (local_steam_id != 0ull && owner_steam_id != 0ull && local_steam_id == owner_steam_id) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping owner direct connect callback reason=%s lobby_id=%llu endpoint=%s owner=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            endpoint.c_str(),
            static_cast<unsigned long long>(owner_steam_id));
        return;
    }

    const uint32 local_ip = network_ ? network_->getOwnIP() : 0u;
    if (local_ip != 0u && local_ip == endpoint_ip) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping self-IP direct connect callback reason=%s lobby_id=%llu endpoint=%s local_ip=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            endpoint.c_str(),
            GBE_FormatIPv4(local_ip).c_str());
        return;
    }

    std::string signature;
    signature.reserve(96);
    signature.append(std::to_string(lobby.lobby_id));
    signature.push_back('|');
    signature.append(std::to_string(lobby.match_id));
    signature.push_back('|');
    signature.append(endpoint);
    if (signature == last_direct_connect_callback_signature_) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate direct connect callback reason=%s lobby_id=%llu endpoint=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            endpoint.c_str());
        return;
    }

    GameServerChangeRequested_t server_change{};
    std::strncpy(server_change.m_rgchServer, endpoint.c_str(), sizeof(server_change.m_rgchServer) - 1);
    callbacks_->addCBResult(server_change.k_iCallback, &server_change, sizeof(server_change), 0.0);

    const std::string connect_command = std::string("+connect ") + endpoint;
    GameRichPresenceJoinRequested_t rich_join{};
    rich_join.m_steamIDFriend = CSteamID(owner_steam_id);
    std::strncpy(rich_join.m_rgchConnect, connect_command.c_str(), sizeof(rich_join.m_rgchConnect) - 1);
    callbacks_->addCBResult(rich_join.k_iCallback, &rich_join, sizeof(rich_join), 0.25);

    last_direct_connect_callback_signature_ = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "queued direct connect callbacks reason=%s lobby_id=%llu match_id=%llu endpoint=%s command=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(lobby.lobby_id),
        static_cast<unsigned long long>(lobby.match_id),
        endpoint.c_str(),
        connect_command.c_str());
}

void DotaGcCoordinator::MaybeQueuePracticeLobbyLaunchPersonaState(
    const char *status,
    const char *lobby_state,
    bool include_party,
    bool include_lobby,
    const char *reason)
{
    // Diagnostic-only donor comparison: skip hex template decoding completely when GC_DOTA_SYNC debug logging is off.
    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, "GC_DOTA_SYNC")) {
        if (!include_lobby)
            last_launch_persona_signature_.clear();
        return;
    }

    const DotaLobbyState lobby = CurrentLobby();
    if (is_server_ || !status || !lobby_state || !include_lobby || lobby.lobby_id == 0) {
        if (!include_lobby)
            last_launch_persona_signature_.clear();
        return;
    }

    const char *template_hex = nullptr;
    if (std::strcmp(status, "#DOTA_RP_INIT") == 0 && std::strcmp(lobby_state, "SERVERSETUP") == 0 && !include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateInitServerSetupHex;
    } else if (std::strcmp(status, "#DOTA_RP_FINDING_MATCH") == 0 && std::strcmp(lobby_state, "SERVERSETUP") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateFindingMatchServerSetupHex;
    } else if (std::strcmp(status, "#DOTA_RP_FINDING_MATCH") == 0 && std::strcmp(lobby_state, "RUN") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStateFindingMatchRunHex;
    } else if (std::strcmp(status, "#DOTA_RP_PRIVATE_LOBBY") == 0 && std::strcmp(lobby_state, "RUN") == 0 && include_party) {
        template_hex = GBE_kDotaLaunchPersonaStatePrivateLobbyRunHex;
    }

    if (!template_hex) {
        last_launch_persona_signature_.clear();
        return;
    }

    std::string signature;
    signature.reserve(96);
    signature.append(status);
    signature.push_back('|');
    signature.append(lobby_state);
    signature.push_back('|');
    signature.push_back(include_party ? '1' : '0');
    signature.push_back('|');
    signature.append(std::to_string(lobby.lobby_id));

    if (signature == last_launch_persona_signature_)
        return;

    std::string persona_message;
    const uint64 steam_id = LocalSteamId64();
    if (steam_id == 0 || !GBE_BuildDotaPersonaStatePeripheralMessage(template_hex, steam_id, lobby.lobby_id, persona_message))
        return;

    last_launch_persona_signature_ = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "built launch persona reason=%s lobby_id=%llu status=%s lobby_state=%s size=%zu (not queued, using SetRichPresence)",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(lobby.lobby_id),
        status,
        lobby_state,
        persona_message.size());
}

void DotaGcCoordinator::ReapplyPracticeLobbyLaunchRichPresence(const char *reason)
{
    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return;

    if (ShouldSuppressAbandonedLobby(lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped reapplying launch rich presence for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state);
        return;
    }

    const bool engine_owns_rich_presence =
        !lobby.abandon_postgame_active &&
        lobby.state == 2u &&
        lobby.game_state >= 2u;

    if (engine_owns_rich_presence) {
        MaybeQueuePracticeLobbyDirectConnectCallback(reason);
        return;
    }

    const char *status = nullptr;
    const char *lobby_state = nullptr;
    bool include_party = false;
    const bool should_present_private_lobby =
        !lobby.abandon_postgame_active &&
        lobby.state == 2u &&
        lobby.game_state >= 1u;

    if (lobby.abandon_postgame_active) {
        status = "#DOTA_RP_PRIVATE_LOBBY";
        lobby_state = "RUN";
        include_party = true;
    } else if (lobby.state == 2u) {
        status = should_present_private_lobby ? "#DOTA_RP_PRIVATE_LOBBY" : "#DOTA_RP_FINDING_MATCH";
        lobby_state = "RUN";
        include_party = true;
    } else if (lobby.state == 1u && lobby.game_state == 0u) {
        if (lobby.server_id != 0) {
            status = "#DOTA_RP_FINDING_MATCH";
            lobby_state = "SERVERSETUP";
            include_party = true;
        } else {
            status = "#DOTA_RP_INIT";
            lobby_state = "SERVERSETUP";
            include_party = false;
        }
    }

    if (!status || !lobby_state)
        return;

    UpdatePracticeLobbyLaunchRichPresence(status, lobby_state, include_party, !lobby.abandon_postgame_active);
    MaybeQueuePracticeLobbyLaunchPersonaState(status, lobby_state, include_party, !lobby.abandon_postgame_active, reason);
    MaybeQueuePracticeLobbyDirectConnectCallback(reason);
}

} // namespace dota
} // namespace gbe
