/* Dota 2 Chat Channels, Broadcast Slots, Rich Presence & Direct Connect Lifecycle */

#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "dota2/econ_unlock_items.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_session_hub.h"
#include "gc_common/gc_message_router.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_set>
#include <vector>
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <dota/dota_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

bool Steam_Game_Coordinator::GBE_HandleDotaJoinChatChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7009 because no local lobby is active");
        return true;
    }

    GBE_DotaJoinChatChannelRequest request{};
    if (!GBE_ParseDotaJoinChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7009 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_chat_channel = true;
    if (GBE_local_lobby.chat_channel_id == 0)
        GBE_local_lobby.chat_channel_id = GBE_GenerateDotaChatChannelId();
    GBE_local_lobby.chat_channel_name = request.channel_name;
    GBE_local_lobby.chat_channel_type = request.has_channel_type ? request.channel_type : 3u;

    if (GBE_local_lobby.generic_lobby_id != 0) {
        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking)
            steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
    }

    GBE_PublishSharedDotaLobbyState("7009_join_chat");

    GBE_LocalLobby lobby_snapshot{};
    if (!GBE_CaptureCurrentDotaLobbyState("7009_join_chat", lobby_snapshot))
        lobby_snapshot = GBE_local_lobby;

    std::string response_7010;
    if (!GBE_BuildDotaJoinChatChannelResponsePayload(
            settings->get_local_steam_id().ConvertToUint64(),
            lobby_snapshot.generic_lobby_id,
            lobby_snapshot.chat_channel_id,
            lobby_snapshot.chat_channel_name,
            std::string(settings->get_local_name()),
            lobby_snapshot.members,
            lobby_snapshot.owner_steam_id,
            lobby_snapshot.owner_name,
            lobby_snapshot.chat_channel_type,
            response_7010)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7010 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7010 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        std::string wrapped_7010;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7010, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7010)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7010 payload for LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7010);
    } else {
        push_incoming_now(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel joined. name=%s channel_id=%llu channel_type=%u members=%zu wrapped=%d",
        GBE_local_lobby.chat_channel_name.c_str(),
        static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
        GBE_local_lobby.chat_channel_type,
        lobby_snapshot.members.size(),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaChatMessageRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7273 because no local lobby is active");
        return true;
    }

    GBE_DotaChatMessageRequest request{};
    if (!GBE_ParseDotaChatMessageBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7273 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    const uint64 channel_id = request.has_channel_id ? request.channel_id : GBE_local_lobby.chat_channel_id;
    const uint32 account_id = request.has_account_id ? request.account_id : settings->get_local_steam_id().GetAccountID();
    const std::string persona_name = request.has_persona_name ? request.persona_name : std::string(settings->get_local_name());

    std::string chat_7273;
    if (!GBE_BuildDotaChatMessagePayload(request_body, request, channel_id, account_id, persona_name, chat_7273)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7273 chat payload channel_id=%llu", static_cast<unsigned long long>(channel_id));
        return true;
    }
    (void)wrapped;
    (void)outer_session_field_raw;

    if (network && GBE_local_lobby.generic_lobby_id != 0) {
        auto steam_message = new Steam_Messages();
        steam_message->set_type(Steam_Messages::FRIEND_CHAT);
        steam_message->set_message(chat_7273);

        Common_Message msg{};
        msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
        msg.set_allocated_steam_messages(steam_message);
        network->sendToAll(&msg, true);
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat message relayed. channel_id=%llu account_id=%u persona=%s text_size=%zu wrapped=%d local_echo=0",
        static_cast<unsigned long long>(channel_id),
        account_id,
        persona_name.c_str(),
        request.text.size(),
        wrapped ? 1 : 0
    );
    return true;
}


bool Steam_Game_Coordinator::GBE_HandleDotaNetworkChatMessage(Common_Message *msg)
{
    if (!msg || !msg->has_steam_messages() || !gc_initialized || gc_profile != GC_PROFILE_DOTA2)
        return false;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)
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
            message.size()
        );
        return true;
    }

    std::string local_channel_body;
    if (!GBE_RewriteProtoVarIntFields(
            message.substr(body_offset),
            { 2u },
            GBE_local_lobby.chat_channel_id,
            local_channel_body))
        return false;

    std::string sender_name;
    const uint64 sender_steam_id = msg->source_id();
    uint32 sender_account_id = request.has_account_id ? request.account_id : 0u;
    if (sender_account_id == 0u && sender_steam_id != 0ull)
        sender_account_id = CSteamID((uint64)sender_steam_id).GetAccountID();
    if (!request.has_persona_name) {
        if (sender_steam_id == settings->get_local_steam_id().ConvertToUint64()) {
            sender_name = std::string(settings->get_local_name());
        } else {
            Steam_Client *steam_client = get_steam_client();
            if (steam_client && steam_client->steam_matchmaking && GBE_local_lobby.generic_lobby_id != 0ull) {
                CSteamID generic_lobby((uint64)GBE_local_lobby.generic_lobby_id);
                CSteamID sender_id((uint64)sender_steam_id);
                if (generic_lobby.IsLobby() && sender_id.IsValid()) {
                    const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby, sender_id, GBE_kDotaGenericLobbyMemberNameKey);
                    if (generic_name && generic_name[0] != '\0')
                        sender_name = std::string(generic_name);
                }
            }

            for (const GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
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
                break;
            }
        }

        if (!sender_name.empty())
            GBE_AppendProtoBytesField(local_channel_body, 3u, sender_name);
    }

    std::string local_channel_message;
    if (!GBE_BuildDotaZeroHeaderPayload(GBE_kDotaChatMessage, local_channel_body, local_channel_message))
        return false;

    push_incoming_now(GBE_kDotaChatMessage | GBE_kProtoMask, local_channel_message);
    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Received network 7273 chat source=%llu size=%zu account_id=%u remote_channel=%llu local_channel=%llu text_size=%zu persona=%s",
        static_cast<unsigned long long>(msg->source_id()),
        message.size(),
        sender_account_id,
        static_cast<unsigned long long>(request.channel_id),
        static_cast<unsigned long long>(GBE_local_lobby.chat_channel_id),
        request.text.size(),
        (request.has_persona_name ? request.persona_name : sender_name).c_str()
    );
    return true;
}


bool Steam_Game_Coordinator::GBE_HandleDotaLeaveChatChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    GBE_DotaLeaveChatChannelRequest request{};
    if (!GBE_ParseDotaLeaveChatChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7272 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    const uint64 local_channel_id = GBE_local_lobby.chat_channel_id;
    const uint64 channel_id = request.channel_id != 0 ? request.channel_id : local_channel_id;
    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint64 lobby_id = GBE_local_lobby.lobby_id;
    const uint64 pre_postgame_channel_id = GBE_local_lobby.abandon_pre_postgame_chat_channel_id;
    const bool leaving_postgame_channel =
        GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.has_chat_channel &&
        local_channel_id != 0 &&
        GBE_local_lobby.chat_channel_type == 18u;
    const bool matches_current_postgame_channel = channel_id == local_channel_id;
    const bool matches_pre_postgame_channel = pre_postgame_channel_id != 0 && channel_id == pre_postgame_channel_id;
    if (!GBE_local_lobby.active || !GBE_local_lobby.has_chat_channel) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Replying 7014 for stale 7272 after lobby reset without restoring lobby state. request_channel=%llu active=%u has_chat=%u local_channel=%llu",
            static_cast<unsigned long long>(channel_id),
            GBE_local_lobby.active ? 1u : 0u,
            GBE_local_lobby.has_chat_channel ? 1u : 0u,
            static_cast<unsigned long long>(local_channel_id)
        );

        if (channel_id == 0) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring stale 7272 after lobby reset because no request channel is available");
            return true;
        }

        std::string stale_response_7014;
        if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, settings->get_local_steam_id().ConvertToUint64(), stale_response_7014)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building stale 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        if (wrapped) {
            if (!outer_session_field_raw) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for stale 7272 channel=%llu", static_cast<unsigned long long>(channel_id));
                return true;
            }

            std::string wrapped_stale_7014;
            if (!GBE_BuildWrappedDotaReplayMessage(stale_response_7014, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_stale_7014)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping stale 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
                return true;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_stale_7014);
        } else {
            push_incoming_now(GBE_kDotaOtherLeftChannel | GBE_kProtoMask, stale_response_7014);
        }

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
                GBE_local_lobby.chat_channel_name,
                std::string(settings->get_local_name()),
                response_7010_postgame)) {
            if (wrapped) {
                if (!outer_session_field_raw) {
                    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
                    return true;
                }

                std::string wrapped_7010_postgame;
                if (GBE_BuildWrappedDotaReplayMessage(response_7010_postgame, *outer_session_field_raw, steam_id, wrapped_7010_postgame)) {
                    push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7010_postgame);
                } else {
                    GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
                }
            } else {
                push_incoming_now(GBE_kDotaJoinChatChannelResponse | GBE_kProtoMask, response_7010_postgame);
            }
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Queued postgame 7010 after normal signout legacy 7272 request_channel=%llu post_channel=%llu lobby_id=%llu",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(lobby_id)
            );
        } else {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building postgame 7010 after signout channel=%llu", static_cast<unsigned long long>(channel_id));
        }
    }
    if (leaving_non_current_channel_during_abandon) {
        GBE_pending_dota_abandon_finalize_after_7014 = true;
        GBE_pending_dota_abandon_finalize_lobby_id = lobby_id;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Handling pre-postgame 7272 during abandon teardown (replying 7014, reset after retrieval). request_channel=%llu current_postgame_channel=%llu pre_postgame_channel=%llu matched_pre=%u lobby_id=%llu",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(local_channel_id),
            static_cast<unsigned long long>(GBE_local_lobby.abandon_pre_postgame_chat_channel_id),
            matches_pre_postgame_channel ? 1u : 0u,
            static_cast<unsigned long long>(lobby_id)
        );
    }

    std::string response_7014;
    if (!GBE_BuildDotaOtherLeftChannelPayload(channel_id, settings->get_local_steam_id().ConvertToUint64(), response_7014)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
        return true;
    }

    if (wrapped) {
        if (!outer_session_field_raw) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7272 channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        std::string wrapped_7014;
        if (!GBE_BuildWrappedDotaReplayMessage(response_7014, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7014)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7014 payload for channel=%llu", static_cast<unsigned long long>(channel_id));
            return true;
        }

        push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7014);
    } else {
        push_incoming_now(GBE_kDotaOtherLeftChannel | GBE_kProtoMask, response_7014);
    }

    if (leaving_postgame_channel) {
        if (!matches_current_postgame_channel) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Handled non-current 7272 during postgame teardown. request_channel=%llu local_channel=%llu pre_postgame_channel=%llu",
                static_cast<unsigned long long>(request.channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(pre_postgame_channel_id)
            );
            return true;
        }

        GBE_UpdateDotaPracticeLobbyLaunchRichPresence("#DOTA_RP_INIT", "SERVERSETUP", false, false);

        // During host disconnect from hero selection, the real client can still be unwinding
        // server/game-rules state after postgame chat leaves. Clearing the entire local/generic
        // lobby snapshot here is too early and can race later disconnect teardown.
        GBE_local_lobby.has_chat_channel = false;
        GBE_local_lobby.chat_channel_id = 0;
        GBE_local_lobby.chat_channel_name.clear();
        GBE_local_lobby.chat_channel_type = 0;
        GBE_local_lobby.abandon_pre_postgame_chat_channel_id = 0;

        std::string persona_message;
        if (!GBE_BuildDotaPersonaStatePeripheralMessage(GBE_kDotaAbandonPersonaStateInitHex, steam_id, lobby_id, persona_message)) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "failed building abandon persona label=7272_init lobby_id=%llu",
                static_cast<unsigned long long>(lobby_id)
            );
        } else {
            // Rich Presence already handled via ISteamFriends::SetRichPresence.
            // Do not push 766 into GC queue -- Dota does not handle it.
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "built abandon persona label=7272_init lobby_id=%llu size=%zu (not queued, using SetRichPresence)",
                static_cast<unsigned long long>(lobby_id),
                persona_message.size()
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Deferred full lobby reset after postgame 7272 to avoid racing disconnect teardown LobbyID=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    } else {
        // Only clear chat state if the request channel matches the current local channel.
        // A stale 7272 from a previous game's PostGame channel should not wipe the current
        // lobby's chat state -- doing so causes the next abandon to lose pre_channel context,
        // which prevents the postgame 7272/7014 from triggering ResetGCMemory and the
        // client never sees the score screen.
        const bool request_matches_local = (channel_id == local_channel_id);
        if (request_matches_local) {
            GBE_local_lobby.has_chat_channel = false;
            GBE_local_lobby.chat_channel_id = 0;
            GBE_local_lobby.chat_channel_name.clear();
            GBE_local_lobby.chat_channel_type = 0;
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Ignoring stale 7272 for non-current channel; preserving current chat state. request_channel=%llu local_channel=%llu lobby_id=%llu state=%u game_state=%u",
                static_cast<unsigned long long>(channel_id),
                static_cast<unsigned long long>(local_channel_id),
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state
            );
            return true;
        }
    }

    // If shared state was already cleared by the normal signout finalize (GBE_FinalizeDotaNormalSignoutAfterCacheUnsubscribed),
    // do not re-publish stale local lobby state back into it. Instead, leave the generic lobby and clear local state.
    if (leaving_postgame_channel && matches_current_postgame_channel && !gbe::dota::GetDotaSessionHub().shared_lobby().valid) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Skipping publish after postgame 7272 because shared state was already cleared by signout finalize LobbyID=%llu",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        // Leave the generic lobby so other members see the lobby destroyed and can clean up.
        GBE_LeaveGenericLobby();
        GBE_local_lobby = GBE_LocalLobby{};
    } else {
        GBE_PublishSharedDotaLobbyState("7272_leave_chat");
    }
    if (!GBE_MaybeHandleDotaPracticeLobbyKicked("7272_leave_chat")) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Chat channel left. channel=%llu wrapped=%d",
            static_cast<unsigned long long>(channel_id),
            wrapped ? 1 : 0
        );
        return true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Chat channel left. channel=%llu wrapped=%d",
        static_cast<unsigned long long>(channel_id),
        wrapped ? 1 : 0
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyJoinBroadcastChannelRequest(const std::string &request_body, uint64 request_job_id, bool has_request_job, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7149 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7149 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = true;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    GBE_local_lobby.broadcast_country_code = request.has_country_code ? request.country_code : std::string();
    GBE_local_lobby.broadcast_description = request.has_description ? request.description : std::string();
    GBE_local_lobby.broadcast_language_code = request.has_language_code ? request.language_code : std::string();
    GBE_PublishSharedDotaLobbyState("7149_join_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7149"))
        return true;

    if (has_request_job) {
        std::string response_7055;
        if (!GBE_BuildDotaPracticeLobbyResponsePayload(request_job_id, response_7055)) {
            GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed building 7055 payload for 7149 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
            return true;
        }

        if (wrapped) {
            if (!outer_session_field_raw) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing wrapped session context for 7149 7055 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            std::string wrapped_7055;
            if (!GBE_BuildWrappedDotaReplayMessage(response_7055, *outer_session_field_raw, settings->get_local_steam_id().ConvertToUint64(), wrapped_7055)) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed wrapping 7055 payload for 7149 LobbyID=%llu", static_cast<unsigned long long>(GBE_local_lobby.lobby_id));
                return true;
            }

            push_incoming_now(GBE_kEMsgClientFromGC | GBE_kProtoMask, wrapped_7055);
        } else {
            push_incoming_now(GBE_kDotaPracticeLobbyResponse | GBE_kProtoMask, response_7055);
        }
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel joined. channel=%u country=%s description=%s language=%s",
        GBE_local_lobby.broadcast_channel_id,
        GBE_local_lobby.broadcast_country_code.c_str(),
        GBE_local_lobby.broadcast_description.c_str(),
        GBE_local_lobby.broadcast_language_code.c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaLobbyUpdateBroadcastChannelInfoRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 7367 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 7367 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = true;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    if (request.has_country_code)
        GBE_local_lobby.broadcast_country_code = request.country_code;
    if (request.has_description)
        GBE_local_lobby.broadcast_description = request.description;
    if (request.has_language_code)
        GBE_local_lobby.broadcast_language_code = request.language_code;
    GBE_PublishSharedDotaLobbyState("7367_update_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "7367"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel info updated. channel=%u country=%s description=%s language=%s",
        GBE_local_lobby.broadcast_channel_id,
        GBE_local_lobby.broadcast_country_code.c_str(),
        GBE_local_lobby.broadcast_description.c_str(),
        GBE_local_lobby.broadcast_language_code.c_str()
    );
    return true;
}

bool Steam_Game_Coordinator::GBE_HandleDotaPracticeLobbyCloseBroadcastChannelRequest(const std::string &request_body, bool wrapped, const std::string *outer_session_field_raw)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Ignoring 8054 because no local lobby is active");
        return true;
    }

    GBE_DotaPracticeLobbyBroadcastChannelRequest request{};
    if (!GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), request)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Failed parsing 8054 body_size=%zu body_prefix=%s",
            request_body.size(),
            GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(request_body.data()), request_body.size(), 48).c_str()
        );
        return true;
    }

    GBE_local_lobby.has_broadcast_channel = false;
    GBE_local_lobby.broadcast_channel_id = request.channel;
    GBE_local_lobby.broadcast_country_code.clear();
    GBE_local_lobby.broadcast_description.clear();
    GBE_local_lobby.broadcast_language_code.clear();
    GBE_PublishSharedDotaLobbyState("8054_close_broadcast");

    if (!GBE_SendDotaPracticeLobbyDetailsUpdate(wrapped, outer_session_field_raw, "8054"))
        return true;

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Broadcast channel closed. channel=%u",
        request.channel
    );
    return true;
}


void Steam_Game_Coordinator::GBE_ResetDotaPracticeLobbyLaunchPeripheralState()
{
    GBE_last_dota_direct_connect_callback_signature.clear();
}

bool Steam_Game_Coordinator::GBE_ShouldTrackDotaPracticeLobbyLateSteamChain() const
{
    return
        GBE_local_lobby.active &&
        GBE_local_lobby.lobby_id != 0;
}

void Steam_Game_Coordinator::GBE_UpdateDotaPracticeLobbyLaunchRichPresence(const char *status, const char *lobby_state, bool include_party, bool include_lobby)
{
    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    char lobby_value[512] = {};
    if (include_lobby) {
        const char *room_name = GBE_local_lobby.room_name.empty() ? "" : GBE_local_lobby.room_name.c_str();
        std::snprintf(
            lobby_value,
            sizeof(lobby_value),
            "lobby_id: %llu lobby_state: %s game_mode: DOTA_GAMEMODE_AP member_count: 1 max_member_count: 10 name: \"%s\" lobby_type: 1",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            lobby_state ? lobby_state : "SERVERSETUP",
            room_name
        );
    }

    steam_client->steam_friends->SetRichPresence("status", status ? status : "");
    steam_client->steam_friends->SetRichPresence("steam_display", status ? status : "");
    steam_client->steam_friends->SetRichPresence("num_params", "0");
    // Declare event levels for all known Battle Pass/event IDs
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, "1");
    }
    const std::string direct_connect_endpoint = include_party
        ? GBE_GetDotaPracticeLobbyFirstConnectEndpoint(GBE_local_lobby.connect)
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
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        direct_connect_endpoint.c_str()
    );
}

void Steam_Game_Coordinator::GBE_ClearDotaPracticeLobbyLaunchRichPresence()
{
    GBE_last_dota_launch_persona_signature.clear();
    GBE_last_dota_direct_connect_callback_signature.clear();

    Steam_Client *steam_client = get_steam_client();
    if (!steam_client || !steam_client->steam_friends)
        return;

    steam_client->steam_friends->SetRichPresence("status", nullptr);
    steam_client->steam_friends->SetRichPresence("steam_display", nullptr);
    steam_client->steam_friends->SetRichPresence("num_params", nullptr);
    // Clear event level keys for all known event IDs
    for (int eid = 7; eid <= 60; eid++) {
        char key[32];
        snprintf(key, sizeof(key), "EventLevel_%d", eid);
        steam_client->steam_friends->SetRichPresence(key, nullptr);
    }
    steam_client->steam_friends->SetRichPresence("connect", nullptr);
    steam_client->steam_friends->SetRichPresence("lobby", nullptr);
    steam_client->steam_friends->SetRichPresence("party", nullptr);
}

void Steam_Game_Coordinator::GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2 || !callbacks)
        return;

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || !GBE_local_lobby.lan)
        return;

    if (GBE_local_lobby.state != 2u || GBE_local_lobby.match_id == 0)
        return;

    const std::string endpoint = GBE_GetDotaPracticeLobbyFirstConnectEndpoint(GBE_local_lobby.connect);
    const uint32 endpoint_ip = GBE_ParseDotaPracticeLobbyConnectIPv4(endpoint);
    if (endpoint.empty() || endpoint_ip == 0u)
        return;

    const uint64 local_steam_id = settings ? settings->get_local_steam_id().ConvertToUint64() : 0ull;
    const uint64 owner_steam_id = GBE_local_lobby.owner_steam_id != 0 ? GBE_local_lobby.owner_steam_id : GBE_GetDotaLobbyOwnerSteamId();
    if (local_steam_id != 0ull && owner_steam_id != 0ull && local_steam_id == owner_steam_id) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping owner direct connect callback reason=%s lobby_id=%llu endpoint=%s owner=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str(),
            static_cast<unsigned long long>(owner_steam_id)
        );
        return;
    }

    const uint32 local_ip = network ? network->getOwnIP() : 0u;
    if (local_ip != 0u && local_ip == endpoint_ip) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping self-IP direct connect callback reason=%s lobby_id=%llu endpoint=%s local_ip=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str(),
            GBE_FormatIPv4(local_ip).c_str()
        );
        return;
    }

    std::string signature;
    signature.reserve(96);
    signature.append(std::to_string(GBE_local_lobby.lobby_id));
    signature.push_back('|');
    signature.append(std::to_string(GBE_local_lobby.match_id));
    signature.push_back('|');
    signature.append(endpoint);
    if (signature == GBE_last_dota_direct_connect_callback_signature) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate direct connect callback reason=%s lobby_id=%llu endpoint=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            endpoint.c_str()
        );
        return;
    }

    GameServerChangeRequested_t server_change{};
    std::strncpy(server_change.m_rgchServer, endpoint.c_str(), sizeof(server_change.m_rgchServer) - 1);
    callbacks->addCBResult(server_change.k_iCallback, &server_change, sizeof(server_change), 0.0);

    const std::string connect_command = std::string("+connect ") + endpoint;
    GameRichPresenceJoinRequested_t rich_join{};
    rich_join.m_steamIDFriend = CSteamID(owner_steam_id);
    std::strncpy(rich_join.m_rgchConnect, connect_command.c_str(), sizeof(rich_join.m_rgchConnect) - 1);
    callbacks->addCBResult(rich_join.k_iCallback, &rich_join, sizeof(rich_join), 0.25);

    GBE_last_dota_direct_connect_callback_signature = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "queued direct connect callbacks reason=%s lobby_id=%llu match_id=%llu endpoint=%s command=%s",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        static_cast<unsigned long long>(GBE_local_lobby.match_id),
        endpoint.c_str(),
        connect_command.c_str()
    );
}

void Steam_Game_Coordinator::GBE_MaybeQueueDotaPracticeLobbyLaunchPersonaState(const char *status, const char *lobby_state, bool include_party, bool include_lobby, const char *reason)
{
    if (is_server || gc_profile != GC_PROFILE_DOTA2 || !status || !lobby_state || !include_lobby || GBE_local_lobby.lobby_id == 0) {
        if (!include_lobby)
            GBE_last_dota_launch_persona_signature.clear();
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
        GBE_last_dota_launch_persona_signature.clear();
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
    signature.append(std::to_string(GBE_local_lobby.lobby_id));

    if (signature == GBE_last_dota_launch_persona_signature) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping duplicate launch persona reason=%s lobby_id=%llu signature=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            signature.c_str()
        );
        return;
    }

    std::string persona_message;
    const uint64 steam_id = settings ? settings->get_local_steam_id().ConvertToUint64() : 0ull;
    if (steam_id == 0 || !GBE_BuildDotaPersonaStatePeripheralMessage(template_hex, steam_id, GBE_local_lobby.lobby_id, persona_message)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "failed building launch persona reason=%s lobby_id=%llu status=%s lobby_state=%s",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            status,
            lobby_state
        );
        return;
    }

    // Rich Presence is already updated via ISteamFriends::SetRichPresence
    // (called by GBE_UpdateDotaPracticeLobbyLaunchRichPresence before this point).
    // Do not push 766 (CMsgClientPersonaState) into GC queue -- Dota does not handle it.
    GBE_last_dota_launch_persona_signature = signature;
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "built launch persona reason=%s lobby_id=%llu status=%s lobby_state=%s size=%zu (not queued, using SetRichPresence)",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        status,
        lobby_state,
        persona_message.size()
    );
}

void Steam_Game_Coordinator::GBE_ReapplyDotaPracticeLobbyLaunchRichPresence(const char *reason)
{
    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0)
        return;

    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipped reapplying launch rich presence for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        return;
    }

    // Once the match is in HERO_SELECTION or later (state=2, game_state>=2),
    // the game engine takes over rich presence (showing hero name, level, etc.).
    // GC must not overwrite it.  This applies to BOTH the client GC (is_server=0)
    // and the server GC (is_server=1) in the host process, since they share the
    // same ISteamFriends interface and either one calling SetRichPresence will
    // clobber the engine's values.
    // Direct connect callback is still needed for reconnect scenarios, so we
    // call it unconditionally below (only for client GC).
    const bool engine_owns_rich_presence =
        !GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.game_state >= 2u;

    if (engine_owns_rich_presence) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping rich presence update (engine owns it during active match) reason=%s lobby_id=%llu state=%u game_state=%u",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        // Still allow direct connect callback for reconnect support.
        GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(reason);
        return;
    }

    const char *status = nullptr;
    const char *lobby_state = nullptr;
    bool include_party = false;
    const bool should_present_private_lobby =
        !GBE_local_lobby.abandon_postgame_active &&
        GBE_local_lobby.state == 2u &&
        GBE_local_lobby.game_state >= 1u;

    if (GBE_local_lobby.abandon_postgame_active) {
        status = "#DOTA_RP_PRIVATE_LOBBY";
        lobby_state = "RUN";
        include_party = true;
    } else if (GBE_local_lobby.state == 2u) {
        if (should_present_private_lobby) {
            status = "#DOTA_RP_PRIVATE_LOBBY";
        } else {
            status = "#DOTA_RP_FINDING_MATCH";
        }
        lobby_state = "RUN";
        include_party = true;
    } else if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u) {
        if (GBE_local_lobby.server_id != 0) {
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

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "reapplying launch rich presence reason=%s lobby_id=%llu state=%u game_state=%u server_id=%llu status=%s lobby_state=%s include_party=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        GBE_local_lobby.state,
        GBE_local_lobby.game_state,
        static_cast<unsigned long long>(GBE_local_lobby.server_id),
        status,
        lobby_state,
        include_party ? 1u : 0u
    );

    GBE_UpdateDotaPracticeLobbyLaunchRichPresence(status, lobby_state, include_party, !GBE_local_lobby.abandon_postgame_active);
    GBE_MaybeQueueDotaPracticeLobbyLaunchPersonaState(status, lobby_state, include_party, !GBE_local_lobby.abandon_postgame_active, reason);
    GBE_MaybeQueueDotaPracticeLobbyDirectConnectCallback(reason);
}

