/* Dota 2 Client/Server Welcome Handshake, Account Responses & Player Item SO Builders */

#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
#include "gc_common/gc_wire_envelope.h"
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
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <dota/dota_gcmessages.pb.h>

using namespace gamecoordinator::tf2;
static bool GBE_RewriteDotaAccountBoundObjectData(const std::string &input, int type_id, uint32 account_id, std::string &output)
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
static bool GBE_PatchDotaWelcomeAccountObjects(std::string &inner_body, uint64 steam_id, uint32 account_id)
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
        if (cache.has_owner_soid() && cache.owner_soid().type() == 1u && cache.owner_soid().id() != steam_id) {
            cache.mutable_owner_soid()->set_id(steam_id);
            ++patched_object_count;
            ++cache_patch_count;
        }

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
static bool GBE_IsDotaRankTypeSupported(uint32 rank_type)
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
        target_gc->push_incoming_immediate(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, unsub_message);
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "pushed player CacheUnsubscribed to target GC: steam64=%llu reason=%s message_size=%zu",
            static_cast<unsigned long long>(player_steam64),
            reason ? reason : "unknown",
            unsub_message.size()
        );
    }

    CMsgSOCacheSubscribed cache_msg;
    auto *owner = cache_msg.mutable_owner_soid();
    owner->set_type(1u);
    owner->set_id(player_steam64);

    auto *subscribed_type = cache_msg.add_objects();
    subscribed_type->set_type_id(1);
    for (const Econ_Item *ep : equipped_items) {
        subscribed_type->add_object_data(target_gc->serialize_item_to_gcprotobuf(*ep, player_steam_id));
    }

    const uint64 cache_version = gbe::dota::GetDotaSessionHub().NextEquipCacheVersion();
    cache_msg.set_version(cache_version);

    std::string cache_message;
    GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_msg.SerializeAsString(), cache_message);
    target_gc->push_incoming_immediate(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "pushed player item CacheSubscribed to target GC: steam64=%llu equipped_items=%zu version=%llu reason=%s message_size=%zu unsub_first=%u",
        static_cast<unsigned long long>(player_steam64),
        equipped_items.size(),
        static_cast<unsigned long long>(cache_version),
        reason ? reason : "unknown",
        cache_message.size(),
        unsubscribe_first ? 1u : 0u
    );
    return true;
}
bool GBE_PushDotaHeroEquippedItemUpdatesToGC(
    Steam_Game_Coordinator *target_gc,
    const CSteamID &player_steam_id,
    uint32 hero_id,
    const std::vector<Econ_Item> &source_items,
    const char *reason)
{
    if (!target_gc || !player_steam_id.BIndividualAccount() || hero_id == 0u)
        return false;

    // Push a targeted CMsgSOMultipleObjects (emsg=26) containing all previously modified/unequipped
    // item IDs for hero_id FIRST (clearing vacated slots), followed by all items currently equipped
    // on hero_id SECOND. This clears stale Strategy Time set swaps on both CLIENT_GC and SERVER_GC
    // (critical on listen servers where SERVER_GC CacheSubscribed can be skipped as [in cache]).
    const std::vector<uint64> recent_modified_ids =
        gbe::dota::GetDotaSessionHub().GetLastEquipModifiedItemsForHero(hero_id);
    std::unordered_set<uint64> include_ids(recent_modified_ids.begin(), recent_modified_ids.end());

    std::vector<const Econ_Item *> unequipped_items;
    std::vector<const Econ_Item *> equipped_items;
    for (const Econ_Item &item : source_items) {
        bool hero_equipped = false;
        for (const auto &[class_id, slot_id] : item.equip_states) {
            (void)slot_id;
            if (class_id == hero_id) {
                hero_equipped = true;
                break;
            }
        }
        if (hero_equipped) {
            equipped_items.push_back(&item);
        } else if (include_ids.count(item.id) != 0) {
            unequipped_items.push_back(&item);
        }
    }

    if (unequipped_items.empty() && equipped_items.empty())
        return false;

    gamecoordinator::tf2::CMsgSOMultipleObjects update_msg;
    auto *owner = update_msg.mutable_owner_soid();
    owner->set_type(1u);
    owner->set_id(player_steam_id.ConvertToUint64());

    for (const Econ_Item *item : unequipped_items) {
        auto *obj = update_msg.add_objects();
        obj->set_type_id(1u);
        obj->set_object_data(target_gc->serialize_item_to_gcprotobuf(*item, player_steam_id));
    }
    for (const Econ_Item *item : equipped_items) {
        auto *obj = update_msg.add_objects();
        obj->set_type_id(1u);
        obj->set_object_data(target_gc->serialize_item_to_gcprotobuf(*item, player_steam_id));
    }

    const size_t updated_items = unequipped_items.size() + equipped_items.size();
    const uint64 cache_version = gbe::dota::GetDotaSessionHub().NextEquipCacheVersion();
    update_msg.set_version(cache_version);
    update_msg.set_service_id(1u);

    std::string update_message;
    GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPracticeLobbyDetailsUpdate, update_msg.SerializeAsString(), update_message);
    target_gc->push_incoming_immediate(GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask, update_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "pushed host hero equipped SOUpdate(26) to %s GC: steam64=%llu hero_id=%u updated_items=%zu unequipped=%zu equipped=%zu recent_modified=%zu version=%llu reason=%s",
        target_gc->is_server_gc() ? "server" : "client",
        static_cast<unsigned long long>(player_steam_id.ConvertToUint64()),
        hero_id,
        updated_items,
        unequipped_items.size(),
        equipped_items.size(),
        include_ids.size(),
        static_cast<unsigned long long>(cache_version),
        reason ? reason : "unknown"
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
    if (!client_gc || client_gc->is_server_gc())
        return false;
    return GBE_PushDotaHeroEquippedItemUpdatesToGC(client_gc, player_steam_id, hero_id, source_items, reason);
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
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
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
    if (!protohdr.AppendToString(&updated))
        return false;
    updated.append(body_ptr, serialized_body_size);
    message.swap(updated);
    return true;
}
bool GBE_ExtractDotaHelloContext(const void *pubData, uint32 cubData, GBE_DotaHelloContext &context)
{
    context = {};

    gbe::gc::GcDecodedPacket pkt;
    if (!gbe::gc::DecodeWrappedClientToGcPacket(GBE_kDotaAppId, 0ull, pubData, cubData, pkt)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "failed decoding wrapped packet pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    if (pkt.inner_emsg != GBE_kEMsgGCClientHello) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "unexpected inner emsg=%u", pkt.inner_emsg);
        return false;
    }

    const uint8 *inner_body = reinterpret_cast<const uint8 *>(pkt.body.data());
    const size_t inner_body_size = pkt.body.size();
    GBE_ProtoFieldView version_field = GBE_FindProtoField(inner_body, inner_body_size, 1u);
    uint64 parsed_version = 0;
    if (!GBE_ExtractProtoFieldUint64(inner_body, inner_body_size, version_field, parsed_version)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "failed to extract version field");
        return false;
    }

    context.valid = true;
    context.version = static_cast<uint32>(parsed_version);
    context.outer_session_field_raw = std::move(pkt.delivery.outer_session_field_raw);
    context.has_source_job = pkt.has_source_job;
    context.source_job_id = pkt.has_source_job ? pkt.source_job_id : 0ull;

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
    if (protohdr.has_job_id_source() && protohdr.job_id_source() != gbe::gc::kJobIdNil) {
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
    if (protohdr.has_job_id_source() && protohdr.job_id_source() != gbe::gc::kJobIdNil) {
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
        bool rewrote_version = false;
        std::string version_rewritten;
        if (!GBE_RewriteProtoVarIntFields(inner_body, { 1u }, context.version, version_rewritten, &rewrote_version) || !rewrote_version) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed rewriting welcome version field version=%u", context.version);
            return false;
        }
        inner_body.swap(version_rewritten);
    }

    if (!GBE_PatchDotaWelcomeAccountObjects(inner_body, steam_id, account_id)) {
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed patching welcome account-bound objects account_id=%u", account_id);
        return false;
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
    if (!protohdr.AppendToString(&message))
        return false;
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
    if (!protohdr.AppendToString(&message))
        return false;

    CMsgServerWelcome protomsg;
    protomsg.set_min_allowed_version(context.min_allowed_version);
    protomsg.set_active_version(context.active_version);
    if (!protomsg.AppendToString(&message))
        return false;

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

    const gbe::gc::GcDeliveryContext delivery =
        gbe::gc::GcDeliveryContext::Wrapped(app_id, steam_id, context.outer_session_field_raw);
    uint32 wire_msg_type = 0;
    if (!gbe::gc::BuildOutboundGcReply(
            delivery,
            GBE_kEMsgGCClientWelcome,
            context.has_source_job,
            context.source_job_id,
            inner_body,
            wire_msg_type,
            message)) {
        return false;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_WELCOME",
        "built wrapped welcome target_job=%llu has_target_job=%d inner_body=%zu total=%zu",
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        inner_body.size(),
        message.size()
    );
    return true;
}
