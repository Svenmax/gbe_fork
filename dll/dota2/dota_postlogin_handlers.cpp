/* Dota 2 Login Sync, Welcome Handshake & Unified/Direct Post-Login GC Dispatch */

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

void Steam_Game_Coordinator::GBE_MaybePrimeDotaServerWelcomeFromCache(const char *reason)
{
    if (!is_server || gc_profile != GC_PROFILE_DOTA2 || !gbe::dota::GetDotaSessionHub().last_server_hello().valid)
        return;

    if (!gc_initialized)
        initialize_gc();

    GBE_RestoreSharedDotaLobbyState("prime_server_welcome");

    if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0 || welcome_received)
        return;

    if (GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "skipping cached ServerWelcome for suppressed abandoned lobby reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        return;
    }

    std::queue<GC_Message> queued_messages = incoming_messages;
    while (!queued_messages.empty()) {
        if (GBE_GC_MaskedEMsg(queued_messages.front().msg_type) == EGCBaseClientMsg::k_EMsgGCServerWelcome)
            return;
        queued_messages.pop();
    }

    std::string welcome_message;
    if (!GBE_BuildDirectDotaServerWelcome(
            settings->get_local_steam_id().ConvertToUint64(),
            settings->get_local_game_id().AppID(),
            gbe::dota::GetDotaSessionHub().last_server_hello(),
            welcome_message)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "failed priming cached ServerWelcome reason=%s lobby_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
        );
        return;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "priming cached ServerWelcome reason=%s lobby_id=%llu size=%zu active_version=%u",
        reason ? reason : "unknown",
        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
        welcome_message.size(),
        gbe::dota::GetDotaSessionHub().last_server_hello().active_version
    );
    push_incoming_now(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);

    std::string runtime_cache_message;
    const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
    const uint32 owner_account_id = GBE_GetDotaLobbyOwnerAccountId();
    const bool launch_started = GBE_local_lobby.match_id != 0;
    const bool built_runtime_cache = GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(
        GBE_local_lobby,
        GBE_local_lobby.owner_name,
        runtime_cache_message,
        true);

    if (built_runtime_cache && !GBE_ShouldSuppressDotaAbandonedLobby(GBE_local_lobby.lobby_id)) {
        GBE_RecordDotaLobbyCacheSubscriptionState(runtime_cache_message, "prime_server_welcome_current_cache_subscribed");
        push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "queued synthetic CacheSubscribed after cached ServerWelcome reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_started=%u owner_steam_id=%llu owner_account_id=%u size=%zu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id),
            launch_started ? 1u : 0u,
            static_cast<unsigned long long>(owner_steam_id),
            owner_account_id,
            runtime_cache_message.size()
        );
    } else if (!built_runtime_cache) {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "failed building synthetic CacheSubscribed after cached ServerWelcome reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    } else {
        GBE_GC_DebugLog(
            "GC_DOTA_SERVER_HELLO",
            "skipped synthetic CacheSubscribed after cached ServerWelcome for suppressed abandoned lobby reason=%s lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            reason ? reason : "unknown",
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
    }
}


void Steam_Game_Coordinator::GBE_PushDotaLoginSyncMessages()
{
    if (GBE_dota_login_sync_sent)
        return;

    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint32 account_id = settings->get_local_steam_id().GetAccountID();

    std::string cache_subscribed_message;
    if (!GBE_BuildDotaDirectReplayMessage(
            GBE_kDotaCacheSubscribedTemplate,
            sizeof(GBE_kDotaCacheSubscribedTemplate),
            account_id,
            steam_id,
            true,
            true,
            false,
            0,
            24u,
            24u,
            0,
            "login cache subscribed template",
            cache_subscribed_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed to build CacheSubscribed replay steamid=%llu accountid=%u", static_cast<unsigned long long>(steam_id), account_id);
        return;
    }

    if (!GBE_PatchDotaLoginCacheSubscribedInventory(cache_subscribed_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "failed patching login CacheSubscribed inventory steamid=%llu accountid=%u", static_cast<unsigned long long>(steam_id), account_id);
    }

    GBE_dota_login_sync_sent = true;
    GBE_GC_DebugLog("GC_DOTA_SYNC", "queueing CacheSubscribed replay size=%zu steamid=%llu accountid=%u", cache_subscribed_message.size(), static_cast<unsigned long long>(steam_id), account_id);
    push_incoming_now(24u | GBE_kProtoMask, cache_subscribed_message);
}


bool Steam_Game_Coordinator::GBE_HandleDotaDirectPostLoginRequest(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    GBE_RestoreSharedDotaLobbyState("direct_post_login_request");

    const uint32 request_emsg = GBE_GC_MaskedEMsg(unMsgType);

    ProtoBufMsgHeader_t hdr{};
    CMsgProtoBufHeader protohdr;
    const uint8 *body = nullptr;
    size_t body_size = 0;
    if (!GBE_ParseDirectProtoContext(pubData, cubData, hdr, protohdr, body, body_size)) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed parsing direct request req=%u len=%u", request_emsg, cubData);
        return false;
    }

    const bool has_source_job = protohdr.has_job_id_source();
    const uint64 source_job = has_source_job ? protohdr.job_id_source() : 0ull;

    {
        gbe::gc::GcDecodedPacket direct_pkt{};
        direct_pkt.valid = true;
        direct_pkt.inner_emsg = request_emsg;
        direct_pkt.has_source_job = has_source_job;
        direct_pkt.source_job_id = source_job;
        direct_pkt.body.assign(reinterpret_cast<const char *>(body), body_size);
        direct_pkt.delivery = gbe::gc::GcDeliveryContext::Direct(
            settings->get_local_game_id().AppID(),
            settings->get_local_steam_id().ConvertToUint64());

        if (GBE_DispatchUnifiedDotaGcRoute(direct_pkt))
            return true;
    }

    // Handle k_EMsgClientToGCUnlockItemStyle (2571) -> reply 2572
    // In LAN mode all styles are unlocked, so always reply with success.
    // Proto: CMsgClientToGCUnlockItemStyle { optional uint64 item_to_unlock = 1; optional uint32 style_index = 2 [default = 255]; repeated uint64 consumable_item_ids = 3; }
    // Proto: CMsgClientToGCUnlockItemStyleResponse { optional EUnlockStyle response = 1 [default = k_UnlockStyle_Succeeded]; optional uint64 item_id = 2; optional uint32 style_index = 3 [default = 255]; }
    if (GBE_HandleDotaDirectEconRequest(request_emsg, body, body_size, has_source_job, source_job))
        return true;

    const uint8 *template_bytes = nullptr;
    size_t template_size = 0;
    const char *template_hex = nullptr;
    uint32 response_emsg = 0;
    bool replace_account = false;
    bool replace_steam_id = false;
    const char *response_note = "";

    if (request_emsg == 8727) {
        std::string response_message;
        if (!GBE_BuildDota8728ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8728u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8728u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8727->8728 minimal success"
        );
        push_incoming_now(8728u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8886) {
        std::string response_message;
        if (!GBE_BuildDota8887ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8887u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8887u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8886->8887 minimal success"
        );
        push_incoming_now(8887u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7427) {
        std::string response_message;
        if (!GBE_BuildDota7428ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7428u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            7428u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "7427->7428 minimal notifications response"
        );
        push_incoming_now(7428u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8793) {
        std::string response_message;
        if (!GBE_BuildDota8794ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8794u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            8794u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "8793->8794 minimal success"
        );
        push_incoming_now(8794u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 4523) {
        std::string response_message;
        if (!GBE_BuildDota4524ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 4524u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=%s",
            request_emsg,
            4524u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            "4523->4524 minimal upload_rate_modifier=1.0"
        );
        push_incoming_now(4524u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7534) {
        uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);

        std::string response_message;
        if (!GBE_BuildDota7535ResponsePayload(static_cast<uint32>(account_id_field), has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7535u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7534->7535 minimal profile card account_id=%u",
            request_emsg,
            7535u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            static_cast<unsigned>(account_id_field)
        );
        push_incoming_now(7535u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 2581) {
        uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), account_id_field);

        std::string response_message;
        if (!GBE_BuildDota2582LookupAccountNameResponsePayload(
                static_cast<uint32>(account_id_field),
                std::string(settings->get_local_name()),
                has_source_job,
                source_job,
                response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 2582u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=2581->2582 lookup account name account_id=%u",
            request_emsg,
            2582u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            static_cast<unsigned>(account_id_field)
        );
        push_incoming_now(2582u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7503) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        const uint32 account_id = settings->get_local_steam_id().GetAccountID();
        std::string response_message;
        if (!GBE_BuildDota7504ResponsePayload(account_id, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7504u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7503->7504 parsed valid=%u fields=%u emoticon data account_id=%u",
            request_emsg,
            7504u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            account_id
        );
        push_incoming_now(7504u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8095) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        const uint32 account_id = settings->get_local_steam_id().GetAccountID();
        std::string response_message;
        if (!GBE_BuildDota8096ResponsePayload(account_id, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8096u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8095->8096 parsed valid=%u fields=%u conduct scorecard account_id=%u",
            request_emsg,
            8096u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            account_id
        );
        push_incoming_now(8096u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8800) {
        const GBE_DotaEmptyRequestShape request_shape = GBE_ParseDotaEmptyRequestShape(body, body_size);
        std::string response_message;
        if (!GBE_BuildDota8801ResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8801u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8800->8801 parsed valid=%u fields=%u coaching summary success",
            request_emsg,
            8801u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count
        );
        push_incoming_now(8801u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8879) {
        const GBE_DotaRankRequestShape request_shape = GBE_ParseDotaRankRequestShape(body, body_size);
        std::string response_message;
        if (!GBE_BuildDota8880ResponsePayload(request_shape, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 8880u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=8879->8880 parsed valid=%u fields=%u has_rank_type=%u rank_type=%u",
            request_emsg,
            8880u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            request_shape.valid ? 1u : 0u,
            request_shape.field_count,
            request_shape.has_rank_type ? 1u : 0u,
            request_shape.rank_type
        );
        push_incoming_now(8880u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 7450) {
        std::vector<uint32> account_ids;
        if (!GBE_ExtractProtoPackedUint32Field(body, body_size, GBE_FindProtoField(body, body_size, 1), account_ids) || account_ids.empty())
            account_ids.push_back(settings->get_local_steam_id().GetAccountID());

        std::string response_message;
        if (!GBE_BuildDota7451BatchPlayerResourcesResponsePayload(account_ids, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7451u);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7450->7451 minimal batch player resources accounts=%zu",
            request_emsg,
            7451u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            account_ids.size()
        );
        push_incoming_now(7451u | GBE_kProtoMask, response_message);

        // After 7451, send per-player item CacheSubscribed so the dedicated
        // server knows each player's equipped cosmetics (loadout).
        // In Valve's system the GC pushes a CMsgSOCacheSubscribed (owner type=1)
        // containing each player's CSOEconItem list.  GBE's server GC does not
        // have this data, so we read it from the client GC (same process) for the
        // local player, and from all_user_items for remote players (populated via
        // network inventory exchange).
        if (is_server && gc_profile == GC_PROFILE_DOTA2) {
            Steam_Client *steam_client = get_steam_client();
            Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;

            for (uint32 target_account_id : account_ids) {
                const uint64 player_steam64 = static_cast<uint64>(target_account_id) + 76561197960265728ull;
                const CSteamID player_steam_id(player_steam64);

                // Determine which item source to use for this player.
                // [FIX] On a listen server the server GC's
                // settings->get_local_steam_id() returns the game-server
                // steam ID (90071999...), NOT the lobby owner's personal
                // steam ID.  So we also check against the lobby owner's
                // steam ID to correctly identify the host player and read
                // their items from the client GC.
                std::vector<const Econ_Item *> equipped_items;

                const uint64 local_steam64 = settings->get_local_steam_id().ConvertToUint64();
                const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
                const bool is_host_player = (player_steam64 == local_steam64 || player_steam64 == owner_steam64);

                if (is_host_player && client_gc) {
                    // Host player: read from client GC (same process)
                    const auto &client_items = client_gc->get_items();
                    for (const auto &item : client_items) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                } else if (all_user_items.count(player_steam64)) {
                    // Remote player: read from all_user_items (received via network)
                    const auto &remote_items = all_user_items.at(player_steam64);
                    for (const auto &item : remote_items) {
                        if (!item.equip_states.empty())
                            equipped_items.push_back(&item);
                    }
                }

                if (equipped_items.empty()) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "no equipped items for player at 7450 time: account_id=%u steam64=%llu is_local=%d is_host=%d has_remote_data=%d",
                        target_account_id,
                        static_cast<unsigned long long>(player_steam64),
                        (player_steam64 == local_steam64) ? 1 : 0,
                        is_host_player ? 1 : 0,
                        all_user_items.count(player_steam64) ? 1 : 0
                    );
                    continue;
                }

                // Build a CMsgSOCacheSubscribed with owner type=1 (player)
                // containing type_id=1 (CSOEconItem) objects.
                std::string owner_soid;
                GBE_AppendProtoVarIntField(owner_soid, 1u, 1u);
                GBE_AppendProtoVarIntField(owner_soid, 2u, player_steam64);

                std::string subscribed_type;
                GBE_AppendProtoVarIntField(subscribed_type, 1u, 1u);
                for (const Econ_Item *item_ptr : equipped_items) {
                    const std::string serialized = client_gc ?
                        client_gc->serialize_item_to_gcprotobuf(*item_ptr, player_steam_id) :
                        serialize_item_to_gcprotobuf(*item_ptr, player_steam_id);
                    GBE_AppendProtoBytesField(subscribed_type, 2u, serialized);
                }

                std::string cache_body;
                GBE_AppendProtoBytesField(cache_body, 2u, subscribed_type);
                GBE_AppendProtoFixed64Field(cache_body, 3u, 1ull);
                GBE_AppendProtoBytesField(cache_body, 4u, owner_soid);

                std::string cache_message;
                GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_body, cache_message);
                push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "pushed player item CacheSubscribed for server: account_id=%u steam64=%llu equipped_items=%zu message_size=%zu",
                    target_account_id,
                    static_cast<unsigned long long>(player_steam64),
                    equipped_items.size(),
                    cache_message.size()
                );
            }
        }

        return true;
    }

    if (request_emsg == 7034) {
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 && GBE_local_lobby.match_id != 0 && (GBE_local_lobby.server_id != 0 || !GBE_local_lobby.connect.empty())) {
            const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
            bool queued_runtime_lobby_update = false;

            bool updated_owner_team_or_slot_from_7034 = false;
            if (request_shape.has_draft_steam_id && request_shape.draft_steam_id == GBE_GetDotaLobbyOwnerSteamId()) {
                if (request_shape.has_draft_team && GBE_local_lobby.owner_team != request_shape.draft_team) {
                    GBE_local_lobby.owner_team = request_shape.draft_team;
                    updated_owner_team_or_slot_from_7034 = true;
                }

                const uint32 draft_owner_slot = request_shape.has_draft_team_slot ? (request_shape.draft_team_slot + 1u) : 0u;
                if (draft_owner_slot != 0u && GBE_local_lobby.owner_slot != draft_owner_slot) {
                    GBE_local_lobby.owner_slot = draft_owner_slot;
                    updated_owner_team_or_slot_from_7034 = true;
                }
            }

            if (updated_owner_team_or_slot_from_7034) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "updated owner team/slot from 7034 draft team=%u slot=%u source_job=%llu state=%u game_state=%u",
                    GBE_local_lobby.owner_team,
                    GBE_local_lobby.owner_slot,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                GBE_PublishSharedDotaLobbyState("7034_draft_team_slot");
            }

            if (request_shape.has_connected_steam_id && request_shape.connected_steam_id == GBE_GetDotaLobbyOwnerSteamId() && request_shape.has_connected_hero_id && request_shape.connected_hero_id != 0u && GBE_local_lobby.owner_hero_id != request_shape.connected_hero_id) {
                GBE_local_lobby.owner_hero_id = request_shape.connected_hero_id;
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "updated owner hero from 7034 request hero_id=%u source_job=%llu state=%u game_state=%u",
                    GBE_local_lobby.owner_hero_id,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                GBE_PublishSharedDotaLobbyState("7034_connected_player_hero");

                if (is_server && gc_profile == GC_PROFILE_DOTA2) {
                    Steam_Client *steam_client = get_steam_client();
                    Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;
                    const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
                    if (client_gc && owner_steam64 != 0ull) {
                        const CSteamID owner_steam_id(owner_steam64);
                        const auto &client_items = client_gc->get_items();
                        // Push to server GC so remote players see host cosmetics
                        if (GBE_PushDotaPlayerEquippedItemsCacheToGC(this, owner_steam_id, client_items, true, "7034_owner_hero_known_server")) {
                            GBE_GC_DebugLog(
                                "GC_DOTA_DIRECT",
                                "replayed host equipped items to server GC after owner hero became known: steam64=%llu hero_id=%u source_job=%llu",
                                static_cast<unsigned long long>(owner_steam64),
                                GBE_local_lobby.owner_hero_id,
                                static_cast<unsigned long long>(source_job)
                            );
                        }
                    }
                }
            }

            if (request_shape.has_connected_steam_id && request_shape.connected_steam_id != 0ull) {
                if (GBE_SetDotaLobbyMemberConnected(request_shape.connected_steam_id, true)) {
                    GBE_PublishSharedDotaLobbyState("7034_connected_player");
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "marked connected player from 7034 steam_id=%llu source_job=%llu state=%u game_state=%u",
                        static_cast<unsigned long long>(request_shape.connected_steam_id),
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                }
            }

            if (request_shape.has_disconnected_steam_id && request_shape.disconnected_steam_id != 0ull) {
                if (GBE_SetDotaLobbyMemberConnected(request_shape.disconnected_steam_id, false)) {
                    GBE_PublishSharedDotaLobbyState("7034_disconnected_player");
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "marked disconnected player from 7034 steam_id=%llu source_job=%llu state=%u game_state=%u",
                        static_cast<unsigned long long>(request_shape.disconnected_steam_id),
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                }
            }

            if (GBE_local_lobby.state == 1u &&
                GBE_local_lobby.game_state == 0u &&
                GBE_local_lobby.launch_phase >= GBE_kDotaLaunchPhaseSetupSynced &&
                GBE_local_lobby.launch_4511_seen) {
                if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after matched 4511/7034", request_emsg, source_job, "7034_launch_run_after_4511"))
                    queued_runtime_lobby_update = true;
            }

            if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u) {
                const std::string request_summary = GBE_FormatDota7034Summary(body, body_size);
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "consumed req=%u source_job=%llu note=prelaunch 7034 observed before RUN apply active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_phase=%s summary=%s",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.active ? 1u : 0u,
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    static_cast<unsigned long long>(GBE_local_lobby.match_id),
                    static_cast<unsigned long long>(GBE_local_lobby.server_id),
                    GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase),
                    request_summary.c_str()
                );
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "consumed req=%u source_job=%llu note=runtime 7034 active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu summary=%s",
                request_emsg,
                static_cast<unsigned long long>(source_job),
                GBE_local_lobby.active ? 1u : 0u,
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                static_cast<unsigned long long>(GBE_local_lobby.match_id),
                static_cast<unsigned long long>(GBE_local_lobby.server_id),
                GBE_FormatDota7034Summary(body, body_size).c_str()
            );

            const bool request_advances_to_hero_selection = request_shape.has_game_state && request_shape.game_state >= 2u;
            const bool request_advances_to_strategy_time =
                (request_shape.has_game_state && request_shape.game_state >= 3u) ||
                (request_shape.has_send_reason && request_shape.send_reason == 10u);

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 1u) {
                if (!GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 wait_for_players", request_emsg, source_job, 2u, 1u))
                    return true;
                queued_runtime_lobby_update = true;
                if (request_advances_to_hero_selection) {
                    uint32 remote_count = 0u;
                    uint32 connected_remote_count = 0u;
                    if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(2u, &remote_count, &connected_remote_count)) {
                        GBE_GC_DebugLog(
                            "GC_DOTA_DIRECT",
                            "holding LAN hero_selection req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                            request_emsg,
                            static_cast<unsigned long long>(source_job),
                            connected_remote_count,
                            remote_count,
                            GBE_local_lobby.state,
                            GBE_local_lobby.game_state,
                            GBE_FormatDota7034Summary(body, body_size).c_str()
                        );
                    } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8870/7034 hero_selection", request_emsg, source_job, 2u, 2u)) {
                        queued_runtime_lobby_update = true;
                    }
                }
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 0u &&
                    GBE_local_lobby.launch_phase >= GBE_kDotaLaunchPhaseRunQueued) {
                if (GBE_TryQueueDotaPrelaunch021("runtime wait_for_players after 7034", request_emsg, source_job))
                    queued_runtime_lobby_update = true;
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 2u && request_advances_to_strategy_time) {
                uint32 remote_count = 0u;
                uint32 connected_remote_count = 0u;
                if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "holding LAN strategy_time req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                        request_emsg,
                        static_cast<unsigned long long>(source_job),
                        connected_remote_count,
                        remote_count,
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        GBE_FormatDota7034Summary(body, body_size).c_str()
                    );
                } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime packet after 8330/7034 strategy_time", request_emsg, source_job, 2u, 3u)) {
                    queued_runtime_lobby_update = true;
                }
            }

            if (GBE_local_lobby.state == 2u &&
                GBE_local_lobby.game_state == 2u &&
                request_shape.has_game_state && request_shape.game_state == 2u &&
                request_shape.has_send_reason && request_shape.send_reason == 2u &&
                GBE_local_lobby.game_mode == 1u) {
                uint32 remote_count = 0u;
                uint32 connected_remote_count = 0u;
                if (GBE_ShouldHoldDotaLanLaunchForRemoteMembers(3u, &remote_count, &connected_remote_count)) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "holding LAN AP fallback strategy_time req=%u source_job=%llu remote_connected=%u remote_total=%u state=%u game_state=%u summary=%s",
                        request_emsg,
                        static_cast<unsigned long long>(source_job),
                        connected_remote_count,
                        remote_count,
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        GBE_FormatDota7034Summary(body, body_size).c_str()
                    );
                } else if (GBE_TryQueueDotaRuntimeLobbyDetailsUpdate("runtime AP hero_selection fallback strategy_time", request_emsg, source_job, 2u, 3u, 1.0)) {
                    queued_runtime_lobby_update = true;
                }
            }

            if (GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 3u) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "consumed req=%u source_job=%llu note=skip synthetic official 032 follow-up and preserve strategy_time state=%u game_state=%u",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
                queued_runtime_lobby_update = true;
            }

            if (!(GBE_local_lobby.state == 2u && GBE_local_lobby.game_state == 10u)) {
                if (GBE_SendDotaPracticeLobbyDetailsUpdate(false, nullptr, "7034_launch_poll")) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "replying req=%u resp=%u source_job=%llu note=7034 direct poll uses runtime 26 fallback state=%u game_state=%u",
                        request_emsg,
                        GBE_kDotaPracticeLobbyDetailsUpdate,
                        static_cast<unsigned long long>(source_job),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state
                    );
                    queued_runtime_lobby_update = true;
                }
            }

            if (queued_runtime_lobby_update) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "continuing req=%u source_job=%llu with connected players reply after runtime 26 updates state=%u game_state=%u",
                    request_emsg,
                    static_cast<unsigned long long>(source_job),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state
                );
            }
        }

        const GBE_Dota7034RequestShape request_shape = GBE_ParseDota7034RequestShape(body, body_size);
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "parsed req=%u source_job=%llu body_size=%zu summary=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_FormatDota7034Summary(body, body_size).c_str()
        );

        // [FIX] Re-push host equipped items when game_state reaches TEAM_SHOWCASE (4).
        // On a listen server the login CacheSubscribed establishes the host's SO cache
        // with 27k items (no equipped_state) in the shared cache.  The equip-forward
        // CacheSubscribed arrives during STRATEGY_TIME before hero spawn, so the server
        // engine sees [in cache] and does not create wearables.  By re-pushing at
        // TEAM_SHOWCASE (when the server engine is about to spawn heroes), we give it
        // a fresh CacheSubscribed with only equipped items so wearables are created.
        if (is_server && !GBE_dota_host_showcase_equip_pushed &&
            request_shape.has_game_state && request_shape.game_state >= 4u &&
            GBE_local_lobby.active && GBE_local_lobby.state == 2u) {
            Steam_Client *steam_client_ptr = get_steam_client();
            Steam_Game_Coordinator *client_gc_ptr = steam_client_ptr ? steam_client_ptr->steam_game_coordinator : nullptr;
            const uint64 owner_steam64 = GBE_GetDotaLobbyOwnerSteamId();
            if (client_gc_ptr && owner_steam64 != 0ull) {
                const CSteamID owner_steam_id(owner_steam64);
                const auto &client_items = client_gc_ptr->get_items();
                if (GBE_PushDotaPlayerEquippedItemsCacheToGC(this, owner_steam_id, client_items, true, "7034_showcase_host_equip_repush")) {
                    GBE_dota_host_showcase_equip_pushed = true;
                    GBE_GC_DebugLog(
                        "GC_DOTA_DIRECT",
                        "re-pushed host equipped items at TEAM_SHOWCASE: steam64=%llu request_game_state=%u lobby_game_state=%u",
                        static_cast<unsigned long long>(owner_steam64),
                        request_shape.game_state,
                        GBE_local_lobby.game_state
                    );
                }
            }
        }

        std::string response_message;
        if (!GBE_BuildDota7034ConnectedPlayersResponsePayload(
                GBE_GetDotaLobbyOwnerSteamId(),
                GBE_local_lobby.state,
                GBE_local_lobby.game_state,
                GBE_local_lobby.owner_team,
                GBE_local_lobby.owner_slot,
                GBE_local_lobby.members,
                request_shape,
                has_source_job,
                source_job,
                response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, 7034u);
            return true;
        }

        size_t response_body_offset = 8u;
        if (response_message.size() >= 8u) {
            uint32 response_header_length = 0;
            std::memcpy(&response_header_length, response_message.data() + 4, sizeof(response_header_length));
            response_body_offset += response_header_length;
        }
        const uint8 *response_body = response_body_offset <= response_message.size()
            ? reinterpret_cast<const uint8 *>(response_message.data() + response_body_offset)
            : nullptr;
        const size_t response_body_size = response_body_offset <= response_message.size()
            ? (response_message.size() - response_body_offset)
            : 0u;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=7034 connected players game_state=%u team=%u slot=%u summary=%s",
            request_emsg,
            7034u,
            static_cast<unsigned long long>(source_job),
            response_message.size(),
            GBE_local_lobby.game_state,
            GBE_local_lobby.owner_team,
            GBE_local_lobby.owner_slot,
            GBE_FormatDota7034Summary(response_body, response_body_size).c_str()
        );
        push_incoming_now(7034u | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 8744u) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed req=%u source_job=%llu body_size=%zu fields=%s body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_FormatProtoTopLevelFieldSummary(body, body_size).c_str(),
            GBE_FormatHexPrefix(body, body_size, 32).c_str()
        );
    }

    if (request_emsg == GBE_kDotaCacheSubscriptionRefresh) {
        uint64 requested_owner_type = 0;
        uint64 requested_owner_id = 0;
        std::string owner_soid;
        if (GBE_ExtractProtoFieldBytes(body, body_size, GBE_FindProtoField(body, body_size, 2u), owner_soid)) {
            GBE_ExtractProtoFieldUint64(
                reinterpret_cast<const uint8 *>(owner_soid.data()),
                owner_soid.size(),
                GBE_FindProtoField(reinterpret_cast<const uint8 *>(owner_soid.data()), owner_soid.size(), 1u),
                requested_owner_type);
            GBE_ExtractProtoFieldUint64(
                reinterpret_cast<const uint8 *>(owner_soid.data()),
                owner_soid.size(),
                GBE_FindProtoField(reinterpret_cast<const uint8 *>(owner_soid.data()), owner_soid.size(), 2u),
                requested_owner_id);
        }

        const bool matches_lobby_owner =
            GBE_local_lobby.active &&
            requested_owner_type == 3u &&
            requested_owner_id != 0 &&
            requested_owner_id == GBE_local_lobby.lobby_id;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed req=%u source_job=%llu note=cache subscription refresh owner_type=%llu owner_id=%llu active=%u lobby_id=%llu state=%u game_state=%u body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(requested_owner_type),
            static_cast<unsigned long long>(requested_owner_id),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            GBE_FormatHexPrefix(body, body_size, 32).c_str()
        );

        if (matches_lobby_owner) {
            std::string response_message;
            if (!GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
                    GBE_local_lobby.lobby_id,
                    GBE_local_lobby.has_cache_version,
                    GBE_local_lobby.cache_version,
                    GBE_local_lobby.has_cache_service_id,
                    GBE_local_lobby.cache_service_id,
                    GBE_local_lobby.cache_service_list,
                    GBE_local_lobby.has_cache_sync_version,
                    GBE_local_lobby.cache_sync_version,
                    response_message)) {
                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "failed building reply req=%u resp=%u lobby_id=%llu",
                    request_emsg,
                    GBE_kDotaCacheSubscribedUpToDate,
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id)
                );
                return true;
            }

            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "replying req=%u resp=%u source_job=%llu size=%zu note=cache subscription refresh acknowledged owner_type=%llu owner_id=%llu version_present=%u service_id_present=%u service_list_count=%zu sync_version_present=%u",
                request_emsg,
                GBE_kDotaCacheSubscribedUpToDate,
                static_cast<unsigned long long>(source_job),
                response_message.size(),
                static_cast<unsigned long long>(requested_owner_type),
                static_cast<unsigned long long>(requested_owner_id),
                GBE_local_lobby.has_cache_version ? 1u : 0u,
                GBE_local_lobby.has_cache_service_id ? 1u : 0u,
                GBE_local_lobby.cache_service_list.size(),
                GBE_local_lobby.has_cache_sync_version ? 1u : 0u
            );
            push_incoming_now(GBE_kDotaCacheSubscribedUpToDate | GBE_kProtoMask, response_message);
            return true;
        }
    }

    // Handle CMsgLeaverDetected (7072) from game server
    // When a player disconnects and later abandons (or the abandon timer expires),
    // the game server sends this message. We update the member's leaver_status
    // and push a lobby update so the Dota client sees the transition from
    // DISCONNECTED to ABANDONED (with left_member_indices updated).
    if (request_emsg == GBE_kDotaLeaverDetected) {
        if (!GBE_local_lobby.active || GBE_local_lobby.lobby_id == 0) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "ignoring 7072 because no local lobby is active");
            return true;
        }

        // Parse steam_id (field 1, fixed64) and leaver_status (field 2, varint)
        uint64 leaver_steam_id = 0ull;
        uint32 leaver_status = 0u;
        uint32 disconnect_reason = 0u;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), leaver_steam_id);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), leaver_status);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 6u), disconnect_reason);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "handling req=7072 LeaverDetected steam_id=%llu leaver_status=%u disconnect_reason=%u lobby_id=%llu state=%u game_state=%u",
            static_cast<unsigned long long>(leaver_steam_id),
            leaver_status,
            disconnect_reason,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );

        if (leaver_steam_id != 0ull && leaver_status != 0u) {
            bool updated = false;
            for (GBE_DotaLobbyMemberState &member : GBE_local_lobby.members) {
                if (member.steam_id == leaver_steam_id) {
                    if (member.leaver_status != leaver_status) {
                        member.leaver_status = leaver_status;
                        member.connected = false;
                        updated = true;
                        GBE_GC_DebugLog(
                            "GC_DOTA_DIRECT",
                            "updated member leaver_status steam_id=%llu leaver_status=%u",
                            static_cast<unsigned long long>(leaver_steam_id),
                            leaver_status
                        );
                    }
                    break;
                }
            }

            if (updated) {
                GBE_PublishSharedDotaLobbyState("7072_leaver_detected");
                GBE_SendDotaPracticeLobbyDetailsUpdate(false, nullptr, "7072_leaver_detected");
            }
        }

        return true;
    }

    if (request_emsg == GBE_kDotaGameMatchSignOutPermissionRequest) {
        std::string response_message;
        if (!GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, GBE_kDotaGameMatchSignOutPermissionResponse);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=signout permission granted",
            request_emsg,
            GBE_kDotaGameMatchSignOutPermissionResponse,
            static_cast<unsigned long long>(source_job),
            response_message.size()
        );
        push_incoming_now(GBE_kDotaGameMatchSignOutPermissionResponse | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == GBE_kDotaSubmitPlayerReportV2) {
        std::string response_message;
        if (!GBE_BuildDotaSubmitPlayerReportResponseV2Payload(body, body_size, has_source_job, source_job, response_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building reply req=%u resp=%u", request_emsg, GBE_kDotaSubmitPlayerReportResponseV2);
            return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "replying req=%u resp=%u source_job=%llu size=%zu note=submit player report v2 success",
            request_emsg,
            GBE_kDotaSubmitPlayerReportResponseV2,
            static_cast<unsigned long long>(source_job),
            response_message.size()
        );
        push_incoming_now(GBE_kDotaSubmitPlayerReportResponseV2 | GBE_kProtoMask, response_message);
        return true;
    }

    if (request_emsg == 4506) {
        // If we are stuck at state=1 (SERVERSETUP) because 4508 never arrived
        // (dedicated server did not restart between matches), use 4506 as the
        // signal to advance the launch to RUN.  This is safe because:
        //  - If 4508 already advanced us to state=2, the state==1 check fails.
        //  - 4506 is "server available acknowledgement" so the server IS ready.
        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "4506 advancing stalled launch: lobby_id=%llu state=%u launch_phase=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_local_lobby.state,
                GBE_DescribeDotaLaunchPhase(GBE_local_lobby.launch_phase)
            );
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 4506 stall recovery", request_emsg, source_job, "4506_launch_run"))
                return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=server available acknowledgement body_size=%zu active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
        return true;
    }

    if (request_emsg == GBE_kSteamTicketAuthComplete) {
        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 5429", request_emsg, source_job, "5429_launch_run"))
                return true;
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=ticket auth complete body_size=%zu active=%u lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            body_size,
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            static_cast<unsigned long long>(GBE_local_lobby.match_id),
            static_cast<unsigned long long>(GBE_local_lobby.server_id)
        );
        return true;
    }

    if (request_emsg == 8870) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=official 8870 launch marker without pending gate active=%u lobby_id=%llu state=%u game_state=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state
        );
        return true;
    }

    if (request_emsg == 4511) {
        uint64 lobby_id = 0;
        GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1u), lobby_id);

        const bool matches_local_lobby = (lobby_id != 0 && lobby_id == GBE_local_lobby.lobby_id);
        if (matches_local_lobby) {
            if (!GBE_local_lobby.launch_4511_seen) {
                GBE_local_lobby.launch_4511_seen = true;
                GBE_PublishSharedDotaLobbyState("4511_lan_server_available_seen");
            }
            GBE_TrySyncDotaLobbyServerIdFromGameServer("4511_lan_server_available");
        }

        if (matches_local_lobby && !incoming_messages.empty()) {
            GCMessageAvailable_t data{};
            data.m_nMessageSize = static_cast<uint32>(incoming_messages.front().msg_body.size());
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
            GBE_GC_DebugLog(
                "GC_CALLBACK",
                "reposted GCMessageAvailable_t after 4511 lobby_id=%llu queued_emsg=%u queue_size=%zu size=%u",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                GBE_GC_MaskedEMsg(incoming_messages.front().msg_type),
                incoming_messages.size(),
                data.m_nMessageSize
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=lan server available notification without launch gating lobby_id=%llu local_lobby_id=%llu matches_local=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            static_cast<unsigned long long>(lobby_id),
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            matches_local_lobby ? 1u : 0u
        );
        return true;
    }

    if (request_emsg == 4508) {
        uint32 public_ip = 0;
        uint32 private_ip = 0;
        uint32 server_port = 0;
        uint32 tv_port = 0;
        uint32 server_type = 0;
        uint32 server_region = 0;
        uint32 relay_slots_max = 0;
        uint32 server_version = 0;
        uint32 server_cluster = 0;
        uint32 assigned_tv_port = 0;
        uint32 allow_custom_games = 0;
        uint32 build_version = 0;

        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 1u), public_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 2u), private_ip);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 3u), server_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 4u), tv_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 7u), server_type);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 8u), server_region);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 13u), relay_slots_max);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 19u), server_version);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 20u), server_cluster);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 22u), assigned_tv_port);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 23u), allow_custom_games);
        GBE_ExtractProtoFieldUint32(body, body_size, GBE_FindProtoField(body, body_size, 24u), build_version);

        // Extract tv_secret_code from field 18 - needed for SourceTV spectating
        // Try fixed64 first (wire type 1), then varint (wire type 0)
        uint64 tv_secret_code = 0;
        {
            GBE_ProtoFieldView f18 = GBE_FindProtoField(body, body_size, 18u);
            if (f18.found) {
                if (f18.wire_type == 1 && f18.value_size == 8) {
                    std::memcpy(&tv_secret_code, body + f18.value_offset, sizeof(tv_secret_code));
                } else if (f18.wire_type == 0) {
                    size_t off = f18.value_offset;
                    GBE_ReadVarUint64(body, body_size, off, tv_secret_code);
                }
                GBE_GC_DebugLog("GC_DOTA_DIRECT",
                    "4508 field_18 found wire_type=%u value_size=%zu tv_secret_code=0x%llx",
                    f18.wire_type, f18.value_size,
                    static_cast<unsigned long long>(tv_secret_code));
            } else {
                // Field 18 not found - dump all fields for diagnosis
                size_t pos = 0;
                std::string field_list;
                while (pos < body_size) {
                    uint32 fn = 0, wt = 0;
                    size_t fo = 0, vo = 0, vs = 0, fe = 0;
                    if (!GBE_ReadNextProtoField(body, body_size, pos, fn, wt, fo, vo, vs, fe))
                        break;
                    if (!field_list.empty()) field_list += ",";
                    field_list += std::to_string(fn) + ":" + std::to_string(wt);
                }
                GBE_GC_DebugLog("GC_DOTA_DIRECT",
                    "4508 field_18 NOT found body_size=%zu fields=[%s]",
                    body_size, field_list.c_str());
            }
        }

        uint32 connect_ip = 0;
        if (!GBE_IsPoisonDotaConnectIPv4(public_ip)) {
            connect_ip = public_ip;
        } else if (!GBE_IsPoisonDotaConnectIPv4(private_ip)) {
            connect_ip = private_ip;
        }
        const std::string runtime_connect = GBE_FormatDotaPracticeLobbyConnectFromIp(connect_ip);
        // 4508 reports the engine's actual listen address — always prefer it over
        // the peer-announce-derived getOwnIP() that was used at launch time.
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0 &&
            !runtime_connect.empty() && runtime_connect != GBE_local_lobby.connect) {
            const std::string previous_connect = GBE_local_lobby.connect;
            GBE_local_lobby.connect = runtime_connect;
            gbe::dota::GetDotaSessionHub().UpdateSharedLobbyEndpoint(
                GBE_local_lobby.lobby_id, &runtime_connect, nullptr, "4508_game_server_info", is_server, static_cast<const void *>(this));

            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "adopted game server address as lobby connect reason=4508_game_server_info lobby_id=%llu previous=%s new=%s",
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                previous_connect.c_str(),
                runtime_connect.c_str()
            );
        }

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=game server info notification public_ip=%s private_ip=%s port=%u tv_port=%u assigned_tv_port=%u type=%u region=%u relay_slots=%u version=%u build=%u cluster=%u custom_games=%u",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_FormatIPv4(public_ip).c_str(),
            GBE_FormatIPv4(private_ip).c_str(),
            server_port,
            tv_port,
            assigned_tv_port,
            server_type,
            server_region,
            relay_slots_max,
            server_version,
            build_version,
            server_cluster,
            allow_custom_games
        );

        GBE_TrySyncDotaLobbyServerIdFromGameServer("4508_game_server_info");

        // Store tv_secret_code and tv_port for SourceTV spectating
        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            if (tv_secret_code != 0)
                GBE_local_lobby.tv_secret_code = tv_secret_code;
            if (tv_port != 0)
                GBE_local_lobby.tv_port = tv_port;
            GBE_PublishDotaPracticeLobbyMetadata("4508_game_server_info");
        }

        if (GBE_HasDotaLaunchServerSetupSync())
            GBE_MarkDotaLaunchPhase(GBE_kDotaLaunchPhaseSetupSynced, "4508_game_server_info");

        if (GBE_local_lobby.state == 1u && GBE_local_lobby.game_state == 0u && GBE_HasDotaLaunchServerSetupSync()) {
            if (GBE_TryAdvanceDotaLaunchToRun("runtime packet after 4508", request_emsg, source_job, "4508_launch_run"))
                return true;
        }

        return true;
    }

    if (request_emsg == GBE_kSteamGamesPlayedWithDataBlob && GBE_ShouldTrackDotaPracticeLobbyLateSteamChain()) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=late steam chain games played observed without synthetic followup active=%u lobby_id=%llu state=%u game_state=%u body_size=%zu body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            body_size,
            GBE_FormatHexPrefix(body, body_size, 48).c_str()
        );
        return true;
    }

    if (request_emsg == GBE_kSteamAuthList && GBE_ShouldTrackDotaPracticeLobbyLateSteamChain()) {
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "consumed req=%u source_job=%llu note=late steam chain auth list observed without synthetic followup active=%u lobby_id=%llu state=%u game_state=%u body_size=%zu body_prefix=%s",
            request_emsg,
            static_cast<unsigned long long>(source_job),
            GBE_local_lobby.active ? 1u : 0u,
            static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
            GBE_local_lobby.state,
            GBE_local_lobby.game_state,
            body_size,
            GBE_FormatHexPrefix(body, body_size, 48).c_str()
        );
        return true;
    }

    // Handle k_EMsgClientToGCEquipItems (2569) -> reply msg 26 (SO Cache update) + msg 2570
    // Official flow: client sends 2569, server replies with msg 26 (CMsgSOMultipleObjects
    // containing updated CSOEconItem with new equipped_state) THEN msg 2570.
    switch (request_emsg) {
        case 2536:
            template_bytes = GBE_kDota2538Template;
            template_size = sizeof(GBE_kDota2538Template);
            response_emsg = 2538;
            response_note = "2536->2538";
            break;
        case 2617:
            template_bytes = GBE_kDota2618Template;
            template_size = sizeof(GBE_kDota2618Template);
            response_emsg = 2618;
            response_note = "2617->2618";
            break;
        case 8137:
            template_bytes = GBE_kDota8136Template;
            template_size = sizeof(GBE_kDota8136Template);
            response_emsg = 8136;
            response_note = "8137->8136";
            break;
        case 8673:
            template_bytes = GBE_kDota8674Template;
            template_size = sizeof(GBE_kDota8674Template);
            response_emsg = 8674;
            response_note = "8673->8674";
            break;
        case 7197:
            template_bytes = GBE_kDota7198Template;
            template_size = sizeof(GBE_kDota7198Template);
            response_emsg = 7198;
            response_note = "7197->7198";
            break;
        case 8729:
            template_hex = GBE_kDota8730TemplateHex;
            response_emsg = 8730;
            response_note = "8729->8730";
            break;
        case 8744:
            template_hex = GBE_kDotaOfficial8745TemplateHex;
            response_emsg = 8745;
            response_note = "8744->8745";
            break;
        case 8330:
            template_hex = GBE_kDota8331TemplateHex;
            response_emsg = 8331;
            response_note = "8330->8331";
            break;
        case 8676:
            template_bytes = GBE_kDota8677Template;
            template_size = sizeof(GBE_kDota8677Template);
            response_emsg = 8677;
            response_note = "8676->8677 + 8678 update";
            break;
        case 7387: {
            uint64 profile_selector = 0;
            if (!GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), profile_selector)) {
                GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed reading 7387 selector body_size=%zu", body_size);
                return true;
            }

            uint64 account_id_field = settings->get_local_steam_id().GetAccountID();
            GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 2), account_id_field);

            // Always use minimal response with owned=true for ALL event selectors.
            // Previous code had hardcoded templates for 0x20 (owned=0) and 0x37 (owned=1)
            // which caused items bound to event 0x20 to show "Unavailable".
            {
                std::string response_message;
                if (!GBE_BuildDota7388MinimalResponsePayload(
                        static_cast<uint32>(profile_selector),
                        static_cast<uint32>(account_id_field),
                        has_source_job,
                        source_job,
                        response_message)) {
                    GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building minimal 7388 selector=%llu", static_cast<unsigned long long>(profile_selector));
                    return true;
                }

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "replying req=%u resp=%u source_job=%llu size=%zu note=7387 selector=%llu owned=true level=1000 account_id=%u",
                    request_emsg,
                    7388u,
                    static_cast<unsigned long long>(source_job),
                    response_message.size(),
                    static_cast<unsigned long long>(profile_selector),
                    static_cast<unsigned>(account_id_field)
                );
                push_incoming_now(7388u | GBE_kProtoMask, response_message);
                return true;
            }
        }
        case 8078:
            template_bytes = GBE_kDota8079Template;
            template_size = sizeof(GBE_kDota8079Template);
            response_emsg = 8079;
            response_note = "8078->8079";
            break;
        case 8853:
            template_bytes = GBE_kDota8854Template;
            template_size = sizeof(GBE_kDota8854Template);
            response_emsg = 8854;
            response_note = "8853->8854";
            break;
        case 9023:
            template_bytes = GBE_kDota9024Template;
            template_size = sizeof(GBE_kDota9024Template);
            response_emsg = 9024;
            response_note = "9023->9024";
            break;
        case 8218: {
            // CMsgClientToGCGiveTip -> CMsgClientToGCGiveTipResponse
            // Return result=0 (success) so tipping works in-game.
            std::string tip_body;
            GBE_AppendProtoVarIntField(tip_body, 1u, 0u); // result = 0 (success)

            std::string tip_response;
            GBE_BuildDotaJobReplyOrZeroHeaderPayload(8219u, has_source_job, source_job, tip_body, tip_response);
            push_incoming_now(8219u | GBE_kProtoMask, tip_response);

            GBE_GC_DebugLog("GC_DOTA_DIRECT", "tip request -> success response source_job=%llu", static_cast<unsigned long long>(source_job));
            return true;
        }
        default:
            GBE_GC_DebugLog(
                "GC_DOTA_DIRECT",
                "no replay template req=%u source_job=%llu body_size=%zu body_prefix=%s",
                request_emsg,
                static_cast<unsigned long long>(source_job),
                body_size,
                GBE_FormatHexPrefix(body, body_size, 32).c_str()
            );
            return false;
    }

    std::string decoded_template;
    if (template_hex != nullptr) {
        if (!GBE_DecodeHexString(template_hex, decoded_template)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed decoding replay template req=%u resp=%u", request_emsg, response_emsg);
            return true;
        }

        template_bytes = reinterpret_cast<const uint8 *>(decoded_template.data());
        template_size = decoded_template.size();
    }

    const bool mirror_source_job_to_target = has_source_job;

    std::string response_message;
    if (!GBE_BuildDotaDirectReplayMessage(
            template_bytes,
            template_size,
            settings->get_local_steam_id().GetAccountID(),
            settings->get_local_steam_id().ConvertToUint64(),
            replace_account,
            replace_steam_id,
            mirror_source_job_to_target,
            source_job,
            request_emsg,
            response_emsg,
            body_size,
            response_note,
            response_message)) {
        GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building replay req=%u resp=%u", request_emsg, response_emsg);
        return true;
    }

    if (request_emsg == 8744u) {
        size_t response_body_offset = 8u;
        if (response_message.size() >= 8u) {
            uint32 response_header_length = 0;
            std::memcpy(&response_header_length, response_message.data() + 4, sizeof(response_header_length));
            response_body_offset += response_header_length;
        }
        const uint8 *response_body = response_body_offset <= response_message.size()
            ? reinterpret_cast<const uint8 *>(response_message.data() + response_body_offset)
            : nullptr;
        const size_t response_body_size = response_body_offset <= response_message.size()
            ? (response_message.size() - response_body_offset)
            : 0u;

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "observed resp=%u for req=%u source_job=%llu body_size=%zu fields=%s body_prefix=%s",
            response_emsg,
            request_emsg,
            static_cast<unsigned long long>(source_job),
            response_body_size,
            GBE_FormatProtoTopLevelFieldSummary(response_body, response_body_size).c_str(),
            GBE_FormatHexPrefix(response_body, response_body_size, 32).c_str()
        );
    }

    GBE_GC_DebugLog("GC_DOTA_DIRECT", "replying req=%u resp=%u source_job=%llu size=%zu note=%s", request_emsg, response_emsg, static_cast<unsigned long long>(source_job), response_message.size(), response_note);
    push_incoming_now(response_emsg | GBE_kProtoMask, response_message);

    if (request_emsg == 8676) {
        std::string followup_message;
        if (!GBE_BuildDotaDirectReplayMessage(
                GBE_kDota8678Template,
                sizeof(GBE_kDota8678Template),
                settings->get_local_steam_id().GetAccountID(),
                settings->get_local_steam_id().ConvertToUint64(),
                false,
                false,
                false,
                0,
                request_emsg,
                8678u,
                body_size,
                "8676 followup 8678",
                followup_message)) {
            GBE_GC_DebugLog("GC_DOTA_DIRECT", "failed building 8678 followup after 8676");
            return true;
        }

        GBE_GC_DebugLog("GC_DOTA_DIRECT", "queueing followup req=%u resp=%u size=%zu note=member.zip unsolicited update", request_emsg, 8678u, followup_message.size());
        push_incoming_now(8678u | GBE_kProtoMask, followup_message);
    }

    return true;
}


bool Steam_Game_Coordinator::GBE_DispatchUnifiedDotaGcRoute(const gbe::gc::GcDecodedPacket &packet)
{
    static const gbe::gc::GcMessageRouter<Steam_Game_Coordinator> router = []() {
        gbe::gc::GcMessageRouter<Steam_Game_Coordinator> r;
        auto outer_ptr = [](const gbe::gc::GcDecodedPacket &p) -> const std::string * {
            return p.delivery.wrapped ? &p.delivery.outer_session_field_raw : nullptr;
        };

        r.Register(GBE_kDotaJoinChatChannel, "JoinChatChannel(7009)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaJoinChatChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLeaveChatChannel, "LeaveChatChannel(7272)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLeaveChatChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaChatMessage, "ChatMessage(7273)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaChatMessageRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyCreate, "PracticeLobbyCreate(7038)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            if (!p.has_source_job) {
                GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Missing request job for 7038 create request");
                return true;
            }
            return gc.GBE_HandleDotaPracticeLobbyCreateRequest(p.body, p.source_job_id, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLobbyList, "LobbyList(8011)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyListRequest(p.has_source_job, p.source_job_id, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaFriendPracticeLobbyListRequest, "FriendPracticeLobbyList(7111)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaFriendPracticeLobbyListRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kGCInviteToLobby, "InviteToLobby(4512)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaInviteToLobbyRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kGCLobbyInviteResponse, "LobbyInviteResponse(4513)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyInviteResponseRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyJoin, "PracticeLobbyJoin(7044)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyJoinRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyLeave, "PracticeLobbyLeave(7040)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyLeaveRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyLaunch, "PracticeLobbyLaunch(7041)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyLaunchRequest(p.delivery.wrapped, outer_ptr(p), p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaPracticeLobbySetDetails, "PracticeLobbySetDetails(7046)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbySetDetailsRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbySetTeamSlot, "PracticeLobbySetTeamSlot(7047)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbySetTeamSlotRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyKick, "PracticeLobbyKick(7081)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyKickRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyJoinBroadcastChannel, "JoinBroadcastChannel(7149)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyJoinBroadcastChannelRequest(p.body, p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaLobbyUpdateBroadcastChannelInfo, "UpdateBroadcastChannelInfo(7367)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaLobbyUpdateBroadcastChannelInfoRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaPracticeLobbyCloseBroadcastChannel, "CloseBroadcastChannel(8054)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaPracticeLobbyCloseBroadcastChannelRequest(p.body, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaDestroyLobbyRequest, "DestroyLobby(8246)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaDestroyLobbyRequest(p.source_job_id, p.has_source_job, p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaAbandonCurrentGame, "AbandonCurrentGame(7035)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaAbandonCurrentGameRequest(p.delivery.wrapped, outer_ptr(p));
        });
        r.Register(GBE_kDotaGameMatchSignOut, "GameMatchSignOut(7004)", [outer_ptr](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaGameMatchSignOutRequest(p.delivery.wrapped, outer_ptr(p), p.has_source_job, p.source_job_id);
        });
        r.Register(GBE_kDotaAddSocket, "AddSocket(1087)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaAddSocketRequest(reinterpret_cast<const uint8 *>(p.body.data()), p.body.size(), p.has_source_job, p.source_job_id);
        }, /*allow_direct=*/true, /*allow_wrapped=*/false);
        r.Register(GBE_kDotaFindTopSourceTVGames, "FindTopSourceTVGames(8009)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaFindTopSourceTVGamesRequest(p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7073u, "SpectateFriendGame(7073)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaSpectateFriendGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        r.Register(7091u, "WatchGame(7091)", [](Steam_Game_Coordinator &gc, const gbe::gc::GcDecodedPacket &p) {
            return gc.GBE_HandleDotaWatchGameRequest(p.body, p.delivery, p.has_source_job, p.source_job_id);
        });
        return r;
    }();
    return router.Dispatch(*this, packet);
}

bool Steam_Game_Coordinator::GBE_HandleDotaWrappedPostLoginRequest(const void *pubData, uint32 cubData)
{
    gbe::gc::GcDecodedPacket packet{};
    if (!gbe::gc::DecodeWrappedClientToGcPacket(
            settings->get_local_game_id().AppID(),
            settings->get_local_steam_id().ConvertToUint64(),
            pubData,
            cubData,
            packet)) {
        return false;
    }
    return GBE_DispatchUnifiedDotaGcRoute(packet);
}

bool Steam_Game_Coordinator::handle_dota_client_message(uint32 unMsgType, const void *pubData, uint32 cubData)
{
    const uint32 masked_emsg = GBE_GC_MaskedEMsg(unMsgType);
    GBE_GC_DebugLog("GC_SEND_DOTA", "outer_emsg=%u len=%u", masked_emsg, cubData);

    GBE_RestoreSharedDotaLobbyState("handle_dota_client_message");

    if (masked_emsg == GBE_kEMsgGCServerHello) {
        GBE_RestoreSharedDotaLobbyState("server_hello");

        GBE_DotaServerHelloContext server_hello_context{};
        if (!GBE_ExtractDirectDotaServerHelloContext(unMsgType, pubData, cubData, server_hello_context)) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored direct ServerHello payload because parsing failed");
            return false;
        }

        gbe::dota::GetDotaSessionHub().RecordServerHello(server_hello_context);

        if (is_server && welcome_received) {
            GBE_GC_DebugLog(
                "GC_DOTA_SERVER_HELLO",
                "skipping ServerWelcome replay because server GC is already connected active_version=%u",
                server_hello_context.active_version
            );
            return true;
        }

        if (is_server) {
            std::queue<GC_Message> queued_messages = incoming_messages;
            while (!queued_messages.empty()) {
                if (GBE_GC_MaskedEMsg(queued_messages.front().msg_type) == EGCBaseClientMsg::k_EMsgGCServerWelcome) {
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "skipping ServerWelcome replay because one is already queued active_version=%u",
                        server_hello_context.active_version
                    );
                    return true;
                }
                queued_messages.pop();
            }
        }

        std::string welcome_message;
        const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
        const uint32 app_id = settings->get_local_game_id().AppID();
        if (!GBE_BuildDirectDotaServerWelcome(steam_id, app_id, server_hello_context, welcome_message)) {
            GBE_GC_DebugLog(
                "GC_SEND_DOTA",
                "failed to build ServerWelcome active_version=%u min_allowed=%u steamid=%llu",
                server_hello_context.active_version,
                server_hello_context.min_allowed_version,
                static_cast<unsigned long long>(steam_id)
            );
            return true;
        }

        GBE_GC_DebugLog(
            "GC_SEND_DOTA",
            "replaying ServerWelcome active_version=%u min_allowed=%u target_job=%llu direct=1",
            server_hello_context.active_version,
            server_hello_context.min_allowed_version,
            static_cast<unsigned long long>(server_hello_context.has_source_job ? server_hello_context.source_job_id : 0ull)
        );

        push_incoming_now(EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask, welcome_message);
        if (is_server && GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            GBE_GC_DebugLog(
                "GC_DOTA_SERVER_HELLO",
                "queued immediate ServerWelcome for active lobby this=%p lobby_id=%llu size=%zu",
                static_cast<void *>(this),
                static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                welcome_message.size()
            );
        }

        if (GBE_local_lobby.active && GBE_local_lobby.lobby_id != 0) {
            if (is_server) {
                std::string runtime_cache_message;
                const uint64 owner_steam_id = GBE_GetDotaLobbyOwnerSteamId();
                const uint32 owner_account_id = GBE_GetDotaLobbyOwnerAccountId();
                const bool launch_started = GBE_local_lobby.match_id != 0;
                const bool built_runtime_cache = GBE_BuildAuthoritativeDotaPracticeLobbyCacheSubscribed(
                    GBE_local_lobby,
                    GBE_local_lobby.owner_name,
                    runtime_cache_message,
                    true);

                if (built_runtime_cache) {
                    GBE_RecordDotaLobbyCacheSubscriptionState(runtime_cache_message, "server_welcome_current_cache_subscribed");
                    push_incoming_now(GBE_kDotaCacheSubscribed | GBE_kProtoMask, runtime_cache_message);
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "queued synthetic CacheSubscribed after ServerWelcome lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu launch_started=%u owner_steam_id=%llu owner_account_id=%u size=%zu",
                        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        static_cast<unsigned long long>(GBE_local_lobby.match_id),
                        static_cast<unsigned long long>(GBE_local_lobby.server_id),
                        launch_started ? 1u : 0u,
                        static_cast<unsigned long long>(owner_steam_id),
                        owner_account_id,
                        runtime_cache_message.size()
                    );
                } else {
                    GBE_GC_DebugLog(
                        "GC_DOTA_SERVER_HELLO",
                        "failed building synthetic CacheSubscribed after ServerWelcome lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu",
                        static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                        GBE_local_lobby.state,
                        GBE_local_lobby.game_state,
                        static_cast<unsigned long long>(GBE_local_lobby.match_id),
                        static_cast<unsigned long long>(GBE_local_lobby.server_id)
                    );
                }

                GBE_GC_DebugLog(
                    "GC_DOTA_SERVER_HELLO",
                    "skipping synthetic direct 7034 after ServerWelcome to match official launch timing lobby_id=%llu state=%u game_state=%u team=%u slot=%u",
                    static_cast<unsigned long long>(GBE_local_lobby.lobby_id),
                    GBE_local_lobby.state,
                    GBE_local_lobby.game_state,
                    GBE_local_lobby.owner_team,
                    GBE_local_lobby.owner_slot
                );
            }
        }

        return true;
    }

    if (masked_emsg != GBE_kEMsgGCClientHello && masked_emsg != GBE_kEMsgClientToGC)
        return GBE_HandleDotaDirectPostLoginRequest(unMsgType, pubData, cubData);

    GBE_DotaHelloContext hello_context{};
    bool direct_message = false;
    if (masked_emsg == GBE_kEMsgGCClientHello) {
        direct_message = true;
        if (!GBE_ExtractDirectDotaHelloContext(unMsgType, pubData, cubData, hello_context)) {
            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored direct ClientHello payload because parsing failed");
            return false;
        }
    } else if (masked_emsg == GBE_kEMsgClientToGC) {
        if (!GBE_ExtractDotaHelloContext(pubData, cubData, hello_context)) {
            if (GBE_HandleDotaWrappedPostLoginRequest(pubData, cubData))
                return true;

            GBE_GC_DebugLog("GC_SEND_DOTA", "ignored ClientToGC payload because it was not a valid Dota ClientHello or supported wrapped request");
            return false;
        }
    } else {
        GBE_GC_DebugLog("GC_SEND_DOTA", "ignored non-Dota-GC message emsg=%u", masked_emsg);
        return false;
    }

    std::string welcome_message;
    const uint64 steam_id = settings->get_local_steam_id().ConvertToUint64();
    const uint32 account_id = settings->get_local_steam_id().GetAccountID();
    const uint32 app_id = settings->get_local_game_id().AppID();

    const bool built = direct_message
        ? GBE_BuildDirectDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message)
        : GBE_BuildDotaClientWelcome(steam_id, app_id, account_id, hello_context, welcome_message);

    if (!built) {
        GBE_GC_DebugLog(
            "GC_SEND_DOTA",
            "failed to build ClientWelcome version=%u steamid=%llu accountid=%u",
            hello_context.version,
            static_cast<unsigned long long>(steam_id),
            account_id
        );
        return true;
    }

    GBE_GC_DebugLog(
        "GC_SEND_DOTA",
        "replaying ClientWelcome version=%u steamid=%llu accountid=%u target_job=%llu direct=%d",
        hello_context.version,
        static_cast<unsigned long long>(steam_id),
        account_id,
        static_cast<unsigned long long>(hello_context.has_source_job ? hello_context.source_job_id : 0ull),
        direct_message ? 1 : 0
    );

    push_incoming_now((direct_message ? GBE_kEMsgGCClientWelcome : GBE_kEMsgClientFromGC) | GBE_kProtoMask, welcome_message);
    if (direct_message)
        GBE_PushDotaLoginSyncMessages();
    return true;
}

