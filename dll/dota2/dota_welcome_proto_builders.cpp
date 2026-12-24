/* Dota 2 Client/Server Welcome Handshake, Account Responses & Player Item SO Builders */

#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>
#include <unordered_set>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>

using namespace gamecoordinator::tf2;
bool GBE_RewriteDotaAccountBoundObjectData(const std::string &input, int type_id, uint32 account_id, std::string &output)
{
    std::string account_output;
    account_output.clear();
    bool saw_account_id = false;

    size_t offset = 0;
    while (offset < input.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(input.data()),
                input.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number == 1u && wire_type == 0u) {
            saw_account_id = true;
            GBE_AppendProtoVarIntField(account_output, 1u, account_id);
            continue;
        }

        account_output.append(input.data() + field_offset, field_end - field_offset);
    }

    if (!saw_account_id)
        GBE_AppendProtoVarIntField(account_output, 1u, account_id);

    if (type_id == 2012) {
        // CSODOTAGameAccountPlus: activate Dota Plus subscription.
        // Keep only field 1 (account_id), rebuild all other fields with active values.
        std::string plus_output;
        size_t ao_offset = 0;
        while (ao_offset < account_output.size()) {
            uint32 fn = 0, wt = 0;
            size_t fo = 0, vo = 0, vs = 0, fe = 0;
            if (!GBE_ReadNextProtoField(
                    reinterpret_cast<const uint8 *>(account_output.data()),
                    account_output.size(), ao_offset, fn, wt, fo, vo, vs, fe))
                return false;
            if (fn == 1u) {
                plus_output.append(account_output.data() + fo, fe - fo);
            }
            // Skip all other fields; we rebuild them below.
        }
        GBE_AppendProtoVarIntField(plus_output, 2u, GBE_kDotaPlusOriginalStartDate);
        GBE_AppendProtoVarIntField(plus_output, 3u, GBE_kDotaPlusFlags);
        GBE_AppendProtoVarIntField(plus_output, 4u, GBE_kDotaPlusStatusActive);
        GBE_AppendProtoVarIntField(plus_output, 5u, 0u);
        GBE_AppendProtoVarIntField(plus_output, 6u, 0u);
        GBE_AppendProtoFixed32Field(plus_output, 7u, 1893456000u); // 2030-01-01
        GBE_AppendProtoFixed64Field(plus_output, 8u, 0ull);
        output.swap(plus_output);
        return true;
    }

    if (type_id != 2002) {
        output.swap(account_output);
        return true;
    }

    bool rewrote_conduct_score = false;
    std::string conduct_output;
    if (!GBE_RewriteProtoVarIntFields(account_output, { 72u }, GBE_kDotaConductScore, conduct_output, &rewrote_conduct_score))
        return false;
    if (!rewrote_conduct_score)
        GBE_AppendProtoVarIntField(conduct_output, 72u, GBE_kDotaConductScore);

    // Clear ban/disable/restriction fields from the welcome account SO;
    // stale donor timestamps cause Dota to show restriction popups.
    // NOTE: field 69 (account_flags) must NOT be cleared -- the client checks
    // bit 0/1 to determine if the account is verified; zeroing it triggers
    // the "unable to verify" (VAC) popup and blocks lobby invite acceptance.
    // Fields cleared:
    //   18  low_priority_until_date
    //   20  prevent_text_chat_until_date
    //   21  prevent_voice_until_date
    //   38  account_disabled_until_date
    //   39  account_disabled_count
    //   41  match_disabled_until_date
    //   42  match_disabled_count
    //   48  low_priority_games_remaining
    //   86  prevent_public_text_chat_until_date
    //   89  ranked_matchmaking_ban_until_date
    //  105  custom_game_disabled_until_date
    //  122  prevent_new_player_chat_until_date
    return GBE_RewriteProtoVarIntFields(conduct_output, { 18u, 20u, 21u, 38u, 39u, 41u, 42u, 48u, 86u, 89u, 105u, 122u }, 0u, output, nullptr);
}
bool GBE_PatchDotaWelcomeAccountObjects(std::string &inner_body, uint32 account_id)
{
    std::string rewritten_body;
    int patched_object_count = 0;
    size_t offset = 0;
    while (offset < inner_body.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(inner_body.data()),
                inner_body.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number != 3u || wire_type != 2u) {
            rewritten_body.append(inner_body.data() + field_offset, field_end - field_offset);
            continue;
        }

        CMsgSOCacheSubscribed cache;
        if (!cache.ParseFromArray(inner_body.data() + value_offset, static_cast<int>(value_size)))
            return false;

        int cache_patch_count = 0;
        for (int object_index = 0; object_index < cache.objects_size(); ++object_index) {
            auto *object = cache.mutable_objects(object_index);
            const int type_id = object->type_id();
            if (type_id != 2002 && type_id != 2012)
                continue;

            for (int data_index = 0; data_index < object->object_data_size(); ++data_index) {
                std::string rewritten_object;
                if (!GBE_RewriteDotaAccountBoundObjectData(object->object_data(data_index), type_id, account_id, rewritten_object))
                    return false;

                object->set_object_data(data_index, rewritten_object);
                ++patched_object_count;
                ++cache_patch_count;
            }
        }

        if (cache_patch_count != 0) {
            GBE_AppendProtoBytesField(rewritten_body, 3u, cache.SerializeAsString());
            continue;
        }

        rewritten_body.append(inner_body.data() + field_offset, field_end - field_offset);
    }

    if (patched_object_count != 0) {
        inner_body.swap(rewritten_body);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "patched welcome account-bound objects count=%d account_id=%u", patched_object_count, account_id);
    }

    return true;
}
GBE_DotaEmptyRequestShape GBE_ParseDotaEmptyRequestShape(const uint8 *data, size_t size)
{
    GBE_DotaEmptyRequestShape shape{};
    shape.valid = true;
    if (!data || size == 0)
        return shape;

    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end)) {
            shape.valid = false;
            break;
        }
        ++shape.field_count;
    }

    return shape;
}
GBE_DotaRankRequestShape GBE_ParseDotaRankRequestShape(const uint8 *data, size_t size)
{
    GBE_DotaRankRequestShape shape{};
    shape.valid = true;
    if (!data || size == 0)
        return shape;

    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end)) {
            shape.valid = false;
            break;
        }

        ++shape.field_count;
        if (field_number == 1u) {
            GBE_ProtoFieldView view{ true, field_number, wire_type, value_offset, value_size };
            if (GBE_ExtractProtoFieldUint32(data, size, view, shape.rank_type))
                shape.has_rank_type = true;
        }
    }

    return shape;
}
bool GBE_IsDotaRankTypeSupported(uint32 rank_type)
{
    switch (rank_type) {
        case 1u:
        case 2u:
        case 3u:
        case 4u:
        case 5u:
        case 6u:
        case 100u:
        case 101u:
            return true;
        default:
            return false;
    }
}
bool GBE_BuildDota8728ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8728u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota8887ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8887u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota7428ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string update;
    GBE_AppendProtoVarIntField(update, 1u, 0u);

    std::string body;
    GBE_AppendProtoBytesField(body, 1u, update);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7428u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota8794ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8794u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota4524ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    const float upload_rate_modifier = 1.0f;
    uint32 upload_rate_modifier_raw = 0;
    std::memcpy(&upload_rate_modifier_raw, &upload_rate_modifier, sizeof(upload_rate_modifier_raw));

    std::string body;
    GBE_AppendProtoFixed32Field(body, 1u, upload_rate_modifier_raw);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(4524u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaGameMatchSignOutPermissionResponse, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDotaGameMatchSignOutResponsePayload(uint64 match_id, uint32 duration, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    if (match_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, match_id);
    GBE_AppendProtoFixed32Field(body, 2u, static_cast<uint32>(std::time(nullptr)));
    GBE_AppendProtoVarIntField(body, 5u, 0u);
    GBE_AppendProtoFixed32Field(body, 7u, 0u);

    std::string signout_summary;
    GBE_AppendProtoVarIntField(signout_summary, 1u, duration);
    GBE_AppendProtoBytesField(body, 8u, signout_summary);

    std::string zero_summary;
    GBE_AppendProtoVarIntField(zero_summary, 1u, 0u);
    GBE_AppendProtoBytesField(body, 9u, zero_summary);
    GBE_AppendProtoBytesField(body, 10u, zero_summary);
    GBE_AppendProtoBytesField(body, 14u, zero_summary);
    GBE_AppendProtoBytesField(body, 15u, zero_summary);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaGameMatchSignOutResponse, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDotaSubmitPlayerReportResponseV2Payload(const uint8 *request_body, size_t request_body_size, bool has_request_job, uint64 request_job_id, std::string &message)
{
    uint64 target_account_id = 0;
    GBE_ExtractProtoFieldUint64(request_body, request_body_size, GBE_FindProtoField(request_body, request_body_size, 1u), target_account_id);

    std::string body;
    if (target_account_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, target_account_id);

    size_t offset = 0;
    while (offset < request_body_size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(request_body, request_body_size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
            break;
        if (field_number == 2u && wire_type == 0) {
            GBE_ProtoFieldView reason_field{};
            reason_field.found = true;
            reason_field.field_number = field_number;
            reason_field.wire_type = wire_type;
            reason_field.value_offset = value_offset;
            reason_field.value_size = value_size;
            uint64 reason = 0;
            if (GBE_ExtractProtoFieldUint64(request_body, request_body_size, reason_field, reason))
                GBE_AppendProtoVarIntField(body, 2u, reason);
        }
        offset = field_end;
    }

    GBE_AppendProtoVarIntField(body, 5u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaSubmitPlayerReportResponseV2, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota7388MinimalResponsePayload(uint32 event_id, uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    // Reply with owned=true and a reasonable event level so that
    // items bound to any event/Battle Pass are not marked "Unavailable".
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1000u);       // total_points
    GBE_AppendProtoVarIntField(body, 2u, 0u);           // total_premium_points
    GBE_AppendProtoVarIntField(body, 3u, event_id);     // event_id
    GBE_AppendProtoVarIntField(body, 4u, 1000u);        // points / event_level
    GBE_AppendProtoVarIntField(body, 5u, 0u);           // premium_points
    GBE_AppendProtoVarIntField(body, 7u, account_id);   // account_id
    GBE_AppendProtoVarIntField(body, 8u, 1u);           // owned = true
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7388u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota7535ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, account_id);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7535u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota2582LookupAccountNameResponsePayload(uint32 account_id, const std::string &account_name, bool has_request_job, uint64 request_job_id, std::string &message)
{
    gamecoordinator::dota::CMsgClientToGCLookupAccountNameResponse proto;
    proto.set_account_id(account_id);
    proto.set_account_name(account_name);
    return GBE_BuildDotaJobReplyPayload(2582u, has_request_job ? request_job_id : UINT64_MAX, proto.SerializeAsString(), message);
}
bool GBE_BuildDota7504ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string emoticon_access;
    GBE_AppendProtoVarIntField(emoticon_access, 1u, account_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 1u, emoticon_access);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7504u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota8096ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    gamecoordinator::dota::CMsgPlayerConductScorecard proto;
    proto.set_account_id(account_id);
    proto.set_raw_behavior_score(GBE_kDotaConductScore);
    proto.set_old_raw_behavior_score(GBE_kDotaConductScore);
    proto.set_behavior_rating(0u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8096u, has_request_job, request_job_id, proto.SerializeAsString(), message);
}
bool GBE_BuildDota8801ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8801u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota8880ResponsePayload(const GBE_DotaRankRequestShape &request_shape, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    const uint32 result = (!request_shape.valid || !request_shape.has_rank_type || !GBE_IsDotaRankTypeSupported(request_shape.rank_type)) ? 2u : 0u;
    GBE_AppendProtoVarIntField(body, 1u, result);
    GBE_AppendProtoVarIntField(body, 2u, 0u);
    GBE_AppendProtoVarIntField(body, 3u, 0u);
    GBE_AppendProtoVarIntField(body, 4u, 0u);
    GBE_AppendProtoVarIntField(body, 5u, 0u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8880u, has_request_job, request_job_id, body, message);
}
bool GBE_BuildDota7451BatchPlayerResourcesResponsePayload(const std::vector<uint32> &account_ids, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    for (uint32 account_id : account_ids) {
        std::string result;
        GBE_AppendProtoVarIntField(result, 1u, account_id);
        GBE_AppendProtoVarIntField(result, 6u, 0u);
        GBE_AppendProtoVarIntField(result, 9u, GBE_kDotaBehaviorLevel);
        GBE_AppendProtoVarIntField(result, 10u, GBE_kDotaBehaviorLevel);
        GBE_AppendProtoVarIntField(result, 14u, GBE_kDotaConductScore);
        GBE_AppendProtoVarIntField(result, 15u, GBE_kDotaConductScore);
        GBE_AppendProtoBytesField(body, 6u, result);
    }

    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7451u, has_request_job, request_job_id, body, message);
}
bool GBE_PushDotaPlayerEquippedItemsCacheToGC(
    Steam_Game_Coordinator *target_gc,
    const CSteamID &player_steam_id,
    const std::vector<Econ_Item> &source_items,
    bool unsubscribe_first,
    const char *reason)
{
    if (!target_gc || !player_steam_id.BIndividualAccount())
        return false;

    std::vector<const Econ_Item *> equipped_items;
    for (const Econ_Item &item : source_items) {
        if (!item.equip_states.empty())
            equipped_items.push_back(&item);
    }

    if (equipped_items.empty())
        return false;

    const uint64 player_steam64 = player_steam_id.ConvertToUint64();

    if (unsubscribe_first) {
        std::string unsub_message;
        GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(1u, player_steam64, unsub_message);
        target_gc->push_incoming_message(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, unsub_message);
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "pushed player CacheUnsubscribed to target GC: steam64=%llu reason=%s message_size=%zu",
            static_cast<unsigned long long>(player_steam64),
            reason ? reason : "unknown",
            unsub_message.size()
        );
    }

    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 1u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, player_steam64);

    std::string subscribed_type;
    GBE_AppendProtoVarIntField(subscribed_type, 1u, 1u);
    for (const Econ_Item *ep : equipped_items) {
        std::string serialized = target_gc->serialize_item_to_gcprotobuf(*ep, player_steam_id);
        GBE_AppendProtoBytesField(subscribed_type, 2u, serialized);
    }

    std::string cache_body;
    GBE_AppendProtoBytesField(cache_body, 2u, subscribed_type);
    GBE_AppendProtoFixed64Field(cache_body, 3u, 1ull);
    GBE_AppendProtoBytesField(cache_body, 4u, owner_soid);

    std::string cache_message;
    GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_body, cache_message);
    target_gc->push_incoming_message(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "pushed player item CacheSubscribed to target GC: steam64=%llu equipped_items=%zu reason=%s message_size=%zu unsub_first=%u",
        static_cast<unsigned long long>(player_steam64),
        equipped_items.size(),
        reason ? reason : "unknown",
        cache_message.size(),
        unsubscribe_first ? 1u : 0u
    );
    return true;
}
bool GBE_PushDotaHeroEquippedItemUpdatesToClientGC(
    Steam_Game_Coordinator *client_gc,
    const CSteamID &player_steam_id,
    uint32 hero_id,
    const std::vector<Econ_Item> &source_items,
    const char *reason)
{
    if (!client_gc || client_gc->is_server_gc() || !player_steam_id.BIndividualAccount() || hero_id == 0u)
        return false;

    // Never send CacheUnsubscribed + equipped-only CacheSubscribed to the host client GC:
    // the client login SO cache holds ~29k unlocked items and wiping it breaks inventory UI.
    // Instead, push a targeted CMsgSOMultipleObjects (emsg=26) containing all items currently
    // equipped on hero_id PLUS any recently modified/unequipped item IDs from msg 2569 so
    // unequipped slots (omitted equipped_state) are also cleared on host self-view.
    const std::vector<uint64> recent_modified_ids =
        gbe::dota::GetDotaSessionHub().GetLastEquipModifiedItemsForHero(hero_id);
    std::unordered_set<uint64> include_ids(recent_modified_ids.begin(), recent_modified_ids.end());

    gamecoordinator::tf2::CMsgSOMultipleObjects update_msg;
    auto *owner = update_msg.mutable_owner_soid();
    owner->set_type(1u);
    owner->set_id(player_steam_id.ConvertToUint64());

    size_t updated_items = 0;
    for (const Econ_Item &item : source_items) {
        bool hero_equipped = false;
        for (const auto &[class_id, slot_id] : item.equip_states) {
            (void)slot_id;
            if (class_id == hero_id) {
                hero_equipped = true;
                break;
            }
        }
        const bool force_include = (include_ids.count(item.id) != 0);
        if (!hero_equipped && !force_include)
            continue;

        auto *obj = update_msg.add_objects();
        obj->set_type_id(1u);
        obj->set_object_data(client_gc->serialize_item_to_gcprotobuf(item, player_steam_id));
        ++updated_items;
    }

    if (updated_items == 0)
        return false;

    const uint64 cache_version = gbe::dota::GetDotaSessionHub().NextEquipCacheVersion();
    update_msg.set_version(cache_version);
    update_msg.set_service_id(1u);

    std::string update_message;
    GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPracticeLobbyDetailsUpdate, update_msg.SerializeAsString(), update_message);
    client_gc->push_incoming_message(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, update_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "pushed host hero equipped SOUpdate(26) to client GC: steam64=%llu hero_id=%u updated_items=%zu recent_modified=%zu version=%llu reason=%s",
        static_cast<unsigned long long>(player_steam_id.ConvertToUint64()),
        hero_id,
        updated_items,
        include_ids.size(),
        static_cast<unsigned long long>(cache_version),
        reason ? reason : "unknown"
    );
    return true;
}
bool GBE_BuildDotaDirectReplayMessage(
    const uint8 *template_bytes,
    size_t template_size,
    uint32 account_id,
    uint64 steam_id,
    bool replace_account,
    bool replace_steam_id,
    bool has_target_job,
    uint64 target_job,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note,
    std::string &message)
{
    message.assign(reinterpret_cast<const char *>(template_bytes), template_size);

    if (!GBE_PatchDotaTemplateIdentifiers(message, account_id, steam_id, replace_account, replace_steam_id, request_emsg, response_emsg, body_size, context_note))
        return false;

    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (message.size() < sizeof(hdr) + hdr.m_cubProtoBufExtHdr)
        return false;

    CMsgProtoBufHeader protohdr;
    if (hdr.m_cubProtoBufExtHdr != 0 && !protohdr.ParseFromArray(message.data() + sizeof(hdr), hdr.m_cubProtoBufExtHdr))
        return false;

    if (has_target_job) {
        protohdr.set_job_id_target(target_job);
    } else {
        protohdr.clear_job_id_target();
    }
    protohdr.clear_job_id_source();

    const size_t old_header_size = hdr.m_cubProtoBufExtHdr;
    const char *body_ptr = message.data() + sizeof(ProtoBufMsgHeader_t) + old_header_size;
    const size_t serialized_body_size = message.size() - sizeof(ProtoBufMsgHeader_t) - old_header_size;

    std::string updated;
    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());
    ser_var<ProtoBufMsgHeader_t>(updated, hdr);
    protohdr.AppendToString(&updated);
    updated.append(body_ptr, serialized_body_size);
    message.swap(updated);
    return true;
}
bool GBE_ExtractDotaHelloContext(const void *pubData, uint32 cubData, GBE_DotaHelloContext &context)
{
    context = {};

    if (!pubData || cubData < 8) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const uint8 *bytes = reinterpret_cast<const uint8 *>(pubData);
    uint32 outer_raw_emsg = 0;
    uint32 outer_header_length = 0;
    std::memcpy(&outer_raw_emsg, bytes, sizeof(outer_raw_emsg));
    std::memcpy(&outer_header_length, bytes + sizeof(outer_raw_emsg), sizeof(outer_header_length));

    if (GBE_GC_MaskedEMsg(outer_raw_emsg) != GBE_kEMsgClientToGC) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "unexpected outer emsg=%u", GBE_GC_MaskedEMsg(outer_raw_emsg));
        return false;
    }

    const size_t outer_header_offset = 8;
    const size_t outer_body_offset = outer_header_offset + outer_header_length;
    if (outer_body_offset > cubData) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "outer body offset overflow header_len=%u cubData=%u", outer_header_length, cubData);
        return false;
    }

    const uint8 *outer_header = bytes + outer_header_offset;
    const uint8 *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = cubData - outer_body_offset;

    GBE_ProtoFieldView outer_session_field = GBE_FindProtoField(outer_header, outer_header_length, 2);
    if (!outer_session_field.found) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "missing outer session field");
        return false;
    }
    context.outer_session_field_raw.assign(
        reinterpret_cast<const char *>(outer_header + outer_session_field.value_offset),
        outer_session_field.value_size
    );

    GBE_ProtoFieldView payload_field = GBE_FindProtoField(outer_body, outer_body_size, 3);
    if (!payload_field.found || payload_field.wire_type != 2 || payload_field.value_size < 8) {
        GBE_GC_DebugLog(
            "GC_DOTA_HELLO",
            "invalid payload field found=%d wire=%u size=%zu",
            payload_field.found ? 1 : 0,
            payload_field.wire_type,
            payload_field.value_size
        );
        return false;
    }

    const uint8 *payload = outer_body + payload_field.value_offset;
    uint32 inner_raw_emsg = 0;
    uint32 inner_header_length = 0;
    std::memcpy(&inner_raw_emsg, payload, sizeof(inner_raw_emsg));
    std::memcpy(&inner_header_length, payload + sizeof(inner_raw_emsg), sizeof(inner_header_length));

    if (GBE_GC_MaskedEMsg(inner_raw_emsg) != GBE_kEMsgGCClientHello) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "unexpected inner emsg=%u", GBE_GC_MaskedEMsg(inner_raw_emsg));
        return false;
    }

    const size_t inner_header_offset = 8;
    const size_t inner_body_offset = inner_header_offset + inner_header_length;
    if (inner_body_offset > payload_field.value_size) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "inner body offset overflow header_len=%u payload_size=%zu", inner_header_length, payload_field.value_size);
        return false;
    }

    const uint8 *inner_header = payload + inner_header_offset;
    const uint8 *inner_body = payload + inner_body_offset;
    const size_t inner_body_size = payload_field.value_size - inner_body_offset;

    GBE_ProtoFieldView version_field = GBE_FindProtoField(inner_body, inner_body_size, 1);
    uint64 parsed_version = 0;
    if (!GBE_ExtractProtoFieldUint64(inner_body, inner_body_size, version_field, parsed_version)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "failed to extract version field");
        return false;
    }

    context.version = static_cast<uint32>(parsed_version);

    if (inner_header_length > 0) {
        GBE_ProtoFieldView source_job_field = GBE_FindProtoField(inner_header, inner_header_length, 11);
        uint64 source_job = 0;
        if (GBE_ExtractProtoFieldUint64(inner_header, inner_header_length, source_job_field, source_job)) {
            context.source_job_id = source_job;
            context.has_source_job = true;
        }
    }

    context.valid = true;
    GBE_GC_DebugLog(
        "GC_DOTA_HELLO",
        "parsed version=%u source_job=%llu has_source_job=%d session_raw_size=%zu",
        context.version,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        context.outer_session_field_raw.size()
    );
    return true;
}
bool GBE_ExtractDirectDotaHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaHelloContext &context)
{
    context = {};

    if (GBE_GC_MaskedEMsg(unMsgType) != GBE_kEMsgGCClientHello) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path rejected msg=%u", GBE_GC_MaskedEMsg(unMsgType));
        return false;
    }

    if (!pubData || cubData < sizeof(ProtoBufMsgHeader_t)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const char *cursor = reinterpret_cast<const char *>(pubData);
    const char *end = cursor + cubData;
    ProtoBufMsgHeader_t hdr = deser_var<ProtoBufMsgHeader_t>(cursor);

    if ((end - cursor) < hdr.m_cubProtoBufExtHdr) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path proto header overflow ext=%u cubData=%u", hdr.m_cubProtoBufExtHdr, cubData);
        return false;
    }

    CMsgProtoBufHeader protohdr;
    if (!protohdr.ParseFromArray(cursor, hdr.m_cubProtoBufExtHdr)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path failed parsing CMsgProtoBufHeader ext=%u", hdr.m_cubProtoBufExtHdr);
        return false;
    }

    cursor += hdr.m_cubProtoBufExtHdr;
    const uint8 *body = reinterpret_cast<const uint8 *>(cursor);
    const size_t body_size = static_cast<size_t>(end - cursor);
    GBE_ProtoFieldView version_field = GBE_FindProtoField(body, body_size, 1);
    uint64 parsed_version = 0;
    if (!GBE_ExtractProtoFieldUint64(body, body_size, version_field, parsed_version)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path failed to extract version field");
        return false;
    }

    context.valid = true;
    context.version = static_cast<uint32>(parsed_version);
    if (protohdr.has_job_id_source()) {
        context.source_job_id = protohdr.job_id_source();
        context.has_source_job = true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_HELLO",
        "direct path parsed version=%u source_job=%llu has_source_job=%d body_size=%zu",
        context.version,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        body_size
    );
    return true;
}
bool GBE_ExtractDirectDotaServerHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaServerHelloContext &context)
{
    context = {};

    if (GBE_GC_MaskedEMsg(unMsgType) != GBE_kEMsgGCServerHello) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path rejected msg=%u", GBE_GC_MaskedEMsg(unMsgType));
        return false;
    }

    if (!pubData || cubData < sizeof(ProtoBufMsgHeader_t)) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const char *cursor = reinterpret_cast<const char *>(pubData);
    const char *end = cursor + cubData;
    ProtoBufMsgHeader_t hdr = deser_var<ProtoBufMsgHeader_t>(cursor);

    if ((end - cursor) < hdr.m_cubProtoBufExtHdr) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path proto header overflow ext=%u cubData=%u", hdr.m_cubProtoBufExtHdr, cubData);
        return false;
    }

    CMsgProtoBufHeader protohdr;
    if (!protohdr.ParseFromArray(cursor, hdr.m_cubProtoBufExtHdr)) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path failed parsing CMsgProtoBufHeader ext=%u", hdr.m_cubProtoBufExtHdr);
        return false;
    }

    cursor += hdr.m_cubProtoBufExtHdr;
    const uint8 *body = reinterpret_cast<const uint8 *>(cursor);
    const size_t body_size = static_cast<size_t>(end - cursor);

    CMsgServerHello protomsg;
    if (!protomsg.ParseFromArray(body, static_cast<int>(body_size)) || !protomsg.has_version()) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path failed parsing CMsgServerHello body_size=%zu", body_size);
        return false;
    }

    const uint32 version = protomsg.version();

    context.valid = true;
    context.active_version = version;
    context.min_allowed_version = version;
    context.compatibility_value = 0;
    context.universe = 0;
    if (protohdr.has_client_steam_id()) {
        context.client_steam_id = protohdr.client_steam_id();
        context.has_client_steam_id = true;
    }
    if (protohdr.has_client_session_id()) {
        context.client_session_id = protohdr.client_session_id();
        context.has_client_session_id = true;
    }
    if (protohdr.has_source_app_id()) {
        context.source_app_id = protohdr.source_app_id();
        context.has_source_app_id = true;
    }
    if (protohdr.has_job_id_source()) {
        context.source_job_id = protohdr.job_id_source();
        context.has_source_job = true;
    }
    if (protohdr.has_gc_msg_src()) {
        context.gc_msg_src = static_cast<uint32>(protohdr.gc_msg_src());
        context.has_gc_msg_src = true;
    }
    if (protohdr.has_gc_dir_index_source()) {
        context.gc_dir_index_source = protohdr.gc_dir_index_source();
        context.has_gc_dir_index_source = true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "direct path parsed active_version=%u min_allowed=%u compat=%llu universe=%u source_job=%llu has_source_job=%d client_steam_id=%llu has_client_steam_id=%d client_session_id=%d has_client_session_id=%d source_app_id=%u has_source_app_id=%d gc_msg_src=%u has_gc_msg_src=%d gc_dir_index_source=%u has_gc_dir_index_source=%d body_size=%zu",
        context.active_version,
        context.min_allowed_version,
        static_cast<unsigned long long>(context.compatibility_value),
        context.universe,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        static_cast<unsigned long long>(context.client_steam_id),
        context.has_client_steam_id ? 1 : 0,
        context.client_session_id,
        context.has_client_session_id ? 1 : 0,
        context.source_app_id,
        context.has_source_app_id ? 1 : 0,
        context.gc_msg_src,
        context.has_gc_msg_src ? 1 : 0,
        context.gc_dir_index_source,
        context.has_gc_dir_index_source ? 1 : 0,
        body_size
    );
    return true;
}
bool GBE_BuildDotaWelcomeBody(uint64 steam_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &inner_body)
{
    if (!context.valid || GBE_kDotaWelcomeInnerBodyOffset >= sizeof(GBE_kDotaClientWelcomeTemplate)) {
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "invalid context valid=%d offset=%zu template_size=%zu", context.valid ? 1 : 0, GBE_kDotaWelcomeInnerBodyOffset, sizeof(GBE_kDotaClientWelcomeTemplate));
        return false;
    }

    inner_body.assign(
        reinterpret_cast<const char *>(GBE_kDotaClientWelcomeTemplate + GBE_kDotaWelcomeInnerBodyOffset),
        sizeof(GBE_kDotaClientWelcomeTemplate) - GBE_kDotaWelcomeInnerBodyOffset
    );

    {
        std::vector<uint8> encoded_version;
        if (!GBE_EncodeVarUint64WithExpectedSize(context.version, GBE_kOldDotaVersionVarint.size(), encoded_version)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "version varint size mismatch version=%u expected=%zu", context.version, GBE_kOldDotaVersionVarint.size());
            return false;
        }
        if (!GBE_FindAndOverwriteBytes(inner_body, GBE_VectorFromBytes(GBE_kOldDotaVersionVarint.data(), GBE_kOldDotaVersionVarint.size()), encoded_version)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed replacing version bytes version=%u", context.version);
            return false;
        }
    }

    if (!GBE_PatchDotaWelcomeAccountObjects(inner_body, account_id)) {
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed patching welcome account-bound objects account_id=%u", account_id);
        return false;
    }

    {
        std::vector<uint8> encoded_steam_id;
        if (!GBE_EncodeVarUint64WithExpectedSize(steam_id, GBE_kOldDotaSteamIdVarint.size(), encoded_steam_id)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "steam_id varint size mismatch steam_id=%llu expected=%zu", static_cast<unsigned long long>(steam_id), GBE_kOldDotaSteamIdVarint.size());
            return false;
        }
        if (!GBE_FindAndOverwriteBytes(inner_body, GBE_VectorFromBytes(GBE_kOldDotaSteamIdVarint.data(), GBE_kOldDotaSteamIdVarint.size()), encoded_steam_id)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed replacing steam_id bytes steam_id=%llu", static_cast<unsigned long long>(steam_id));
            return false;
        }
    }

    GBE_GC_DebugLog("GC_DOTA_WELCOME", "prepared welcome body size=%zu", inner_body.size());
    return true;
}
bool GBE_BuildDirectDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message)
{
    std::string inner_body;
    if (!GBE_BuildDotaWelcomeBody(steam_id, account_id, context, inner_body))
        return false;

    std::string proto_header;
    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = GBE_kEMsgGCClientWelcome | GBE_kProtoMask;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(steam_id);
    protohdr.set_client_session_id(1);
    protohdr.set_source_app_id(app_id);
    if (context.has_source_job) {
        protohdr.set_job_id_target(context.source_job_id);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "direct path mirroring source_job=%llu into target_job", static_cast<unsigned long long>(context.source_job_id));
    }

    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());
    message.clear();
    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    protohdr.AppendToString(&message);
    message.append(inner_body);

    GBE_GC_DebugLog("GC_DOTA_WELCOME", "built direct welcome header=%u body=%zu total=%zu", hdr.m_cubProtoBufExtHdr, inner_body.size(), message.size());
    return true;
}
bool GBE_BuildDirectDotaServerWelcome(uint64 steam_id, uint32 app_id, const GBE_DotaServerHelloContext &context, std::string &message)
{
    if (!context.valid) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "invalid server hello context");
        return false;
    }

    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(context.has_client_steam_id ? context.client_steam_id : steam_id);
    if (context.has_client_session_id) {
        protohdr.set_client_session_id(context.client_session_id);
    } else {
        protohdr.set_client_session_id(1);
    }
    protohdr.set_source_app_id(context.has_source_app_id ? context.source_app_id : app_id);
    if (context.has_source_job)
        protohdr.set_job_id_target(context.source_job_id);
    if (context.has_gc_msg_src)
        protohdr.set_gc_msg_src(static_cast<GCProtoBufMsgSrc>(context.gc_msg_src));
    if (context.has_gc_dir_index_source)
        protohdr.set_gc_dir_index_source(context.gc_dir_index_source);

    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());

    message.clear();
    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    protohdr.AppendToString(&message);

    CMsgServerWelcome protomsg;
    protomsg.set_min_allowed_version(context.min_allowed_version);
    protomsg.set_active_version(context.active_version);
    protomsg.AppendToString(&message);

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "built direct ServerWelcome active_version=%u min_allowed=%u target_job=%llu client_steam_id=%llu client_session_id=%d source_app_id=%u gc_msg_src=%u gc_dir_index_source=%u total=%zu",
        context.active_version,
        context.min_allowed_version,
        static_cast<unsigned long long>(context.has_source_job ? context.source_job_id : 0ull),
        static_cast<unsigned long long>(context.has_client_steam_id ? context.client_steam_id : steam_id),
        context.has_client_session_id ? context.client_session_id : 1,
        context.has_source_app_id ? context.source_app_id : app_id,
        context.has_gc_msg_src ? context.gc_msg_src : 0u,
        context.has_gc_dir_index_source ? context.gc_dir_index_source : 0u,
        message.size()
    );
    return true;
}
bool GBE_BuildDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message)
{
    std::string inner_body;
    if (!GBE_BuildDotaWelcomeBody(steam_id, account_id, context, inner_body))
        return false;

    std::string inner_header;
    if (context.has_source_job) {
        GBE_AppendProtoVarIntField(inner_header, 10, context.source_job_id);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "mirroring source_job=%llu into inner target_job", static_cast<unsigned long long>(context.source_job_id));
    }

    std::string inner_payload;
    GBE_AppendLittleEndian32(inner_payload, GBE_kEMsgGCClientWelcome | GBE_kProtoMask);
    GBE_AppendLittleEndian32(inner_payload, static_cast<uint32>(inner_header.size()));
    inner_payload.append(inner_header);
    inner_payload.append(inner_body);

    std::string outer_body;
    GBE_AppendProtoVarIntField(outer_body, 1, app_id);
    GBE_AppendProtoVarIntField(outer_body, 2, GBE_kEMsgGCClientWelcome | GBE_kProtoMask);
    GBE_AppendProtoBytesField(outer_body, 3, inner_payload);

    std::string outer_header;
    // The outer fixed64 steamid lives outside the inner template, so we rebuild that header directly.
    GBE_AppendProtoFixed64Field(outer_header, 1, steam_id);
    GBE_AppendVarUint64(outer_header, (static_cast<uint64>(2) << 3) | 0u);
    outer_header.append(context.outer_session_field_raw);

    message.clear();
    GBE_AppendLittleEndian32(message, GBE_kEMsgClientFromGC | GBE_kProtoMask);
    GBE_AppendLittleEndian32(message, static_cast<uint32>(outer_header.size()));
    message.append(outer_header);
    message.append(outer_body);
    GBE_GC_DebugLog(
        "GC_DOTA_WELCOME",
        "built welcome outer_size=%zu inner_header=%zu inner_body=%zu total=%zu",
        outer_header.size(),
        inner_header.size(),
        inner_body.size(),
        message.size()
    );
    return true;
}
