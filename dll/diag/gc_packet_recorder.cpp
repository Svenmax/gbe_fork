#include "diag/gc_packet_recorder.h"
#include "gc_csgo/csgo_gc_coordinator.h"
#include "diag/gbe_diag_log.h"
#include "gc_common/gc_wire_envelope.h"

#ifndef GBE_NO_PROTOBUF
#include <dota/dota_gcmessages.pb.h>
#include <csgo/csgo_gcmessages.pb.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace gbe {
namespace diag {

namespace {

std::atomic<int> g_override_enabled{-1}; // -1 = use env, 0 = force off, 1 = force on

bool CheckEnvFlag() noexcept {
    if (const char *v = std::getenv("GBE_TRACE_PACKETS"); v && *v) {
        return std::strcmp(v, "1") == 0 || std::strcmp(v, "true") == 0 || std::strcmp(v, "on") == 0;
    }
    return false;
}

#ifndef GBE_NO_PROTOBUF
std::unique_ptr<google::protobuf::Message> CreateKnownProtoMessage(uint32_t app_id, uint32_t emsg) {
    if (csgo::SupportsApp(app_id)) {
        using namespace gamecoordinator::csgo;
        switch (emsg) {
            case 21u:   return std::make_unique<CMsgSOSingleObject>();
            case 23u:   return std::make_unique<CMsgSOSingleObject>();
            case 24u:   return std::make_unique<CMsgSOCacheSubscribed>();
            case 25u:   return std::make_unique<CMsgSOCacheUnsubscribed>();
            case 26u:   return std::make_unique<CMsgSOMultipleObjects>();
            case 1025u: return std::make_unique<CMsgUseItem>();
            case 1050u: return std::make_unique<CMsgRequestInventoryRefresh>();
            case 1059u: return std::make_unique<CMsgAdjustItemEquippedState>();
            case 1074u: return std::make_unique<CMsgIncrementKillCountAttribute>();
            case 1077u: return std::make_unique<CMsgSetItemPositions>();
            case 1086u: return std::make_unique<CMsgApplySticker>();
            case 1087u: return std::make_unique<CMsgItemAcknowledged>();
            case 1090u: return std::make_unique<CMsgGCItemCustomizationNotification>();
            case 1092u: return std::make_unique<CMsgCasketItem>();
            case 1093u: return std::make_unique<CMsgCasketItem>();
            case 1094u: return std::make_unique<CMsgCasketItem>();
            case 4004u: return std::make_unique<CMsgClientWelcome>();
            case 4005u: return std::make_unique<CMsgClientWelcome>();
            case 4006u: return std::make_unique<CMsgClientHello>();
            case 4007u: return std::make_unique<CMsgServerHello>();
            case 9109u: return std::make_unique<CMsgGCCStrike15_v2_MatchmakingClient2GCHello>();
            case 9110u: return std::make_unique<CMsgGCCStrike15_v2_MatchmakingGC2ClientHello>();
            case 9156u: return std::make_unique<CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest>();
            case 9157u: return std::make_unique<CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockResponse>();
            case 9164u: return std::make_unique<CMsgGCCStrike15_v2_ClientRequestJoinServerData>();
            case 9189u: return std::make_unique<CMsgGCCStrike15_v2_Party_Register>();
            case 9194u: return std::make_unique<CMsgGCCStrike15_v2_ClientGCRankUpdate>();
            case 9201u: return std::make_unique<CMsgGCCStrike15_v2_GetEventFavorites_Request>();
            case 9203u: return std::make_unique<CMsgGCCStrike15_v2_GetEventFavorites_Response>();
            default: return nullptr;
        }
    }

    if (app_id != 570u) {
        return nullptr;
    }

    using namespace gamecoordinator::dota;
    switch (emsg) {
        case 1092u: return std::make_unique<CMsgGCRequestCrateItems>();
        case 1093u: return std::make_unique<CMsgGCRequestCrateItemsResponse>();
        case 2510u: return std::make_unique<CGCStorePurchaseInit>();
        case 2511u: return std::make_unique<CGCStorePurchaseInitResponse>();
        case 2569u: return std::make_unique<CMsgClientToGCEquipItems>();
        case 2570u: return std::make_unique<CMsgClientToGCEquipItemsResponse>();
        case 2571u: return std::make_unique<CMsgClientToGCUnlockItemStyle>();
        case 2572u: return std::make_unique<CMsgClientToGCUnlockItemStyleResponse>();
        case 2577u: return std::make_unique<CMsgClientToGCSetItemStyle>();
        case 2578u: return std::make_unique<CMsgClientToGCSetItemStyleResponse>();
        case 2581u: return std::make_unique<CMsgClientToGCLookupAccountName>();
        case 2582u: return std::make_unique<CMsgClientToGCLookupAccountNameResponse>();
        case 4502u: return std::make_unique<CMsgInvitationCreated>();
        case 4512u: return std::make_unique<CMsgInviteToLobby>();
        case 4513u: return std::make_unique<CMsgLobbyInviteResponse>();
        case 7009u: return std::make_unique<CMsgDOTAJoinChatChannel>();
        case 7010u: return std::make_unique<CMsgDOTAJoinChatChannelResponse>();
        case 7013u: return std::make_unique<CMsgDOTAOtherJoinedChatChannel>();
        case 7014u: return std::make_unique<CMsgDOTAOtherLeftChatChannel>();
        case 7034u: return std::make_unique<CMsgConnectedPlayers>();
        case 7038u: return std::make_unique<CMsgPracticeLobbyCreate>();
        case 7044u: return std::make_unique<CMsgPracticeLobbyJoin>();
        case 7046u: return std::make_unique<CMsgPracticeLobbySetDetails>();
        case 7047u: return std::make_unique<CMsgPracticeLobbySetTeamSlot>();
        case 7072u: return std::make_unique<CMsgLeaverDetected>();
        case 7073u: return std::make_unique<CMsgSpectateFriendGame>();
        case 7074u: return std::make_unique<CMsgSpectateFriendGameResponse>();
        case 7081u: return std::make_unique<CMsgPracticeLobbyKick>();
        case 7091u: return std::make_unique<CMsgWatchGame>();
        case 7092u: return std::make_unique<CMsgWatchGameResponse>();
        case 7112u: return std::make_unique<CMsgFriendPracticeLobbyListResponse>();
        case 7113u: return std::make_unique<CMsgPracticeLobbyJoinResponse>();
        case 7149u: return std::make_unique<CMsgPracticeLobbyJoinBroadcastChannel>();
        case 7272u: return std::make_unique<CMsgDOTALeaveChatChannel>();
        case 7273u: return std::make_unique<CMsgDOTAChatMessage>();
        case 7367u: return std::make_unique<CMsgDOTABroadcastChannelUpdate>();
        case 8010u: return std::make_unique<CMsgGCToClientFindTopSourceTVGamesResponse>();
        case 8012u: return std::make_unique<CMsgPracticeLobbyListResponse>();
        case 8054u: return std::make_unique<CMsgPracticeLobbyCloseBroadcastChannel>();
        case 8096u: return std::make_unique<CMsgPlayerConductScorecard>();
        case 8209u: return std::make_unique<CMsgDOTAClaimEventAction>();
        case 8210u: return std::make_unique<CMsgDOTAClaimEventActionResponse>();
        default:    return nullptr;
    }
}
#endif

} // namespace

const char *LookupGcEMsgName(uint32_t app_id, uint32_t masked_emsg) noexcept {
    // Shared Valve GC System & SO Cache messages
    switch (masked_emsg) {
        case 21u:   return "k_ESOMsg_Create";
        case 22u:   return "k_ESOMsg_Update";
        case 23u:   return "k_ESOMsg_Destroy";
        case 24u:   return "k_ESOMsg_CacheSubscribed";
        case 25u:   return "k_ESOMsg_CacheUnsubscribed";
        case 26u:   return "k_ESOMsg_UpdateMultiple";
        case 27u:   return "k_ESOMsg_CacheSubscriptionCheck";
        case 28u:   return "k_ESOMsg_CacheSubscriptionRefresh";
        case 29u:   return "k_ESOMsg_CacheSubscribedUpToDate";
        case 4004u: return "k_EMsgGCClientWelcome";
        case 4005u: return "k_EMsgGCServerWelcome";
        case 4006u: return "k_EMsgGCClientHello";
        case 4007u: return "k_EMsgGCServerHello";
        case 4502u: return "k_EMsgGCInvitationCreated";
        case 4512u: return "k_EMsgGCInviteToLobby";
        case 4513u: return "k_EMsgGCLobbyInviteResponse";
        case 5452u: return "k_EMsgClientToGC";
        case 5453u: return "k_EMsgClientFromGC";
        default: break;
    }

    if (csgo::SupportsApp(app_id)) {
        switch (masked_emsg) {
            case 1002u: return "k_EMsgGCCraft";
            case 1003u: return "k_EMsgGCCraftResponse";
            case 1004u: return "k_EMsgGCDelete";
            case 1006u: return "k_EMsgGCNameItem";
            case 1007u: return "k_EMsgGCUnlockCrate";
            case 1008u: return "k_EMsgGCUnlockCrateResponse";
            case 1019u: return "k_EMsgGCNameBaseItem";
            case 1025u: return "k_EMsgGCUseItemRequest";
            case 1030u: return "k_EMsgGCRemoveItemName";
            case 1050u: return "k_EMsgGCRequestInventoryRefresh";
            case 1059u: return "k_EMsgGCAdjustItemEquippedState";
            case 1062u: return "k_EMsgGCItemAcknowledged__DEPRECATED";
            case 1074u: return "k_EMsgGC_IncrementKillCountAttribute";
            case 1077u: return "k_EMsgGCSetItemPositions";
            case 1086u: return "k_EMsgGCApplySticker";
            case 1087u: return "k_EMsgGCItemAcknowledged";
            case 1090u: return "k_EMsgGCItemCustomizationNotification";
            case 1092u: return "k_EMsgGCCasketItemAdd";
            case 1093u: return "k_EMsgGCCasketItemExtract";
            case 1094u: return "k_EMsgGCCasketItemLoadContents";
            case 4011u: return "k_EMsgGCClientHelloPartner";
            case 4012u: return "k_EMsgGCClientHelloPW";
            case 4013u: return "k_EMsgGCClientHelloR2";
            case 4014u: return "k_EMsgGCClientHelloR3";
            case 4015u: return "k_EMsgGCClientHelloR4";
            case 9109u: return "k_EMsgGCCStrike15_v2_MatchmakingClient2GCHello";
            case 9110u: return "k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello";
            case 9156u: return "k_EMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest";
            case 9157u: return "k_EMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockResponse";
            case 9164u: return "k_EMsgGCCStrike15_v2_ClientRequestJoinServerData";
            case 9189u: return "k_EMsgGCCStrike15_v2_Party_Register";
            case 9194u: return "k_EMsgGCCStrike15_v2_ClientGCRankUpdate";
            case 9201u: return "k_EMsgGCCStrike15_v2_GetEventFavorites_Request";
            case 9203u: return "k_EMsgGCCStrike15_v2_GetEventFavorites_Response";
            default: return "UNKNOWN_EMSG";
        }
    }

    if (app_id != 570u) {
        return "UNKNOWN_EMSG";
    }

    switch (masked_emsg) {
        case 1025u: return "k_EMsgGCUseItemRequest";
        case 1026u: return "k_EMsgGCUseItemResponse";
        case 1087u: return "k_EMsgGCAddSocket";
        case 1090u: return "k_EMsgGCAddSocketResponse";
        case 1092u: return "k_EMsgGCRequestCrateItems";
        case 1093u: return "k_EMsgGCRequestCrateItemsResponse";
        case 2510u: return "k_EMsgGCStorePurchaseInit";
        case 2511u: return "k_EMsgGCStorePurchaseInitResponse";
        case 2569u: return "k_EMsgClientToGCEquipItems";
        case 2570u: return "k_EMsgClientToGCEquipItemsResponse";
        case 2571u: return "k_EMsgClientToGCUnlockItemStyle";
        case 2572u: return "k_EMsgClientToGCUnlockItemStyleResponse";
        case 2574u: return "k_EMsgClientToGCUnlockCrate";
        case 2575u: return "k_EMsgClientToGCUnlockCrateResponse";
        case 2577u: return "k_EMsgClientToGCSetItemStyle";
        case 2578u: return "k_EMsgClientToGCSetItemStyleResponse";
        case 2581u: return "k_EMsgClientToGCLookupAccountName";
        case 2582u: return "k_EMsgClientToGCLookupAccountNameResponse";
        case 4506u: return "k_EMsgGameServerInfo";
        case 4508u: return "k_EMsgGCToRelayConnect";
        case 4511u: return "k_EMsgGameserverCrashReport";
        case 7004u: return "k_EMsgGCGameMatchSignOut";
        case 7005u: return "k_EMsgGCGameMatchSignOutResponse";
        case 7009u: return "k_EMsgGCJoinChatChannel";
        case 7010u: return "k_EMsgGCJoinChatChannelResponse";
        case 7013u: return "k_EMsgGCOtherJoinedChannel";
        case 7014u: return "k_EMsgGCOtherLeftChannel";
        case 7034u: return "k_EMsgGCConnectedPlayers";
        case 7035u: return "k_EMsgGCAbandonCurrentGame";
        case 7038u: return "k_EMsgGCPracticeLobbyCreate";
        case 7040u: return "k_EMsgGCPracticeLobbyLeave";
        case 7041u: return "k_EMsgGCPracticeLobbyLaunch";
        case 7044u: return "k_EMsgGCPracticeLobbyJoin";
        case 7046u: return "k_EMsgGCPracticeLobbySetDetails";
        case 7047u: return "k_EMsgGCPracticeLobbySetTeamSlot";
        case 7055u: return "k_EMsgGCPracticeLobbyResponse";
        case 7072u: return "k_EMsgGCLeaverDetected";
        case 7073u: return "k_EMsgGCSpectateFriendGame";
        case 7074u: return "k_EMsgGCSpectateFriendGameResponse";
        case 7081u: return "k_EMsgGCPracticeLobbyKick";
        case 7091u: return "k_EMsgGCWatchGame";
        case 7092u: return "k_EMsgGCWatchGameResponse";
        case 7102u: return "k_EMsgGCPopup";
        case 7111u: return "k_EMsgGCFriendPracticeLobbyListRequest";
        case 7112u: return "k_EMsgGCFriendPracticeLobbyListResponse";
        case 7113u: return "k_EMsgGCPracticeLobbyJoinResponse";
        case 7149u: return "k_EMsgGCPracticeLobbyJoinBroadcastChannel";
        case 7272u: return "k_EMsgGCLeaveChatChannel";
        case 7273u: return "k_EMsgGCChatMessage";
        case 7367u: return "k_EMsgGCLobbyUpdateBroadcastChannelInfo";
        case 7381u: return "k_EMsgGCGameMatchSignOutPermissionRequest";
        case 7382u: return "k_EMsgGCGameMatchSignOutPermissionResponse";
        case 8009u: return "k_EMsgGCFindTopSourceTVGames";
        case 8010u: return "k_EMsgGCFindTopSourceTVGamesResponse";
        case 8011u: return "k_EMsgGCLobbyList";
        case 8012u: return "k_EMsgGCLobbyListResponse";
        case 8054u: return "k_EMsgGCPracticeLobbyCloseBroadcastChannel";
        case 8095u: return "k_EMsgPlayerConductScorecardRequest";
        case 8096u: return "k_EMsgPlayerConductScorecard";
        case 8209u: return "k_EMsgDOTAClaimEventAction";
        case 8210u: return "k_EMsgDOTAClaimEventActionResponse";
        case 8246u: return "k_EMsgGCDestroyLobbyRequest";
        case 8247u: return "k_EMsgGCDestroyLobbyResponse";
        default:    return "UNKNOWN_EMSG";
    }
}

bool IsPacketRecorderEnabled() noexcept {
    const int ov = g_override_enabled.load(std::memory_order_relaxed);
    if (ov >= 0)
        return ov == 1;
    static const int cached_env = CheckEnvFlag() ? 1 : 0;
    if (cached_env == 1)
        return true;
    return GetLevel() >= Level::Trace;
}

void SetPacketRecorderEnabled(bool enabled) noexcept {
    g_override_enabled.store(enabled ? 1 : 0, std::memory_order_relaxed);
}

void RecordGcPacket(
    PacketDir dir,
    bool is_server,
    const void *gc_instance,
    uint32_t app_id,
    uint32_t raw_or_masked_emsg,
    bool wrapped,
    bool has_job,
    uint64_t job_id,
    const void *body_data,
    size_t body_size) noexcept {
    if (!IsPacketRecorderEnabled())
        return;

    const uint32_t emsg = gbe::gc::MaskEMsg(raw_or_masked_emsg);
    const char *role = is_server ? "SERVER_GC" : "CLIENT_GC";
    const char *arrow = (dir == PacketDir::SendToGc) ? "TX->GC" : "RX<-GC";
    const char *name = LookupGcEMsgName(app_id, emsg);

    char job_buf[32] = "none";
    if (has_job) {
        std::snprintf(job_buf, sizeof(job_buf), "0x%llx", static_cast<unsigned long long>(job_id));
    }

    std::string decoded_summary;
#ifndef GBE_NO_PROTOBUF
    if (body_data && body_size <= 65536u) {
        if (auto proto = CreateKnownProtoMessage(app_id, emsg)) {
            if (proto->ParseFromArray(body_data, static_cast<int>(body_size))) {
                decoded_summary = proto->ShortDebugString();
                if (decoded_summary.size() > 512u) {
                    decoded_summary.resize(512u);
                    decoded_summary += "...";
                }
            }
        }
    }
#endif

    if (!decoded_summary.empty()) {
        LogInst(Level::Info, role, gc_instance, "GC_PKT_TAP",
                "%s app=%u emsg=%u(%s) mode=%s job=%s body_len=%zu proto={%s}",
                arrow, app_id, emsg, name, wrapped ? "wrapped" : "direct",
                job_buf, body_size, decoded_summary.c_str());
    } else {
        char hex_buf[160]{};
        FormatHexPreview(body_data, body_size, 32u, hex_buf, sizeof(hex_buf));
        LogInst(Level::Info, role, gc_instance, "GC_PKT_TAP",
                "%s app=%u emsg=%u(%s) mode=%s job=%s body_len=%zu hex=[%s]",
                arrow, app_id, emsg, name, wrapped ? "wrapped" : "direct",
                job_buf, body_size, hex_buf);
    }
}

} // namespace diag
} // namespace gbe
