// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_session.h"

namespace gbe::csgo {

void CsgoGcCoordinator::Impl::Publish(const InventoryChangeMessages &result) {
    for (const auto &destroyed : result.client.destroyed)
        Send(k_ESOMsg_Destroy, destroyed);
    for (const auto &created : result.client.created)
        Send(k_ESOMsg_Create, created);
    if (result.client.updated.objects_modified_size())
        Send(k_ESOMsg_UpdateMultiple, result.client.updated);
    if (result.notification.has_request())
        Send(k_EMsgGCItemCustomizationNotification, result.notification);
    if (serverId && result.changed)
        SendSnapshot();
}

bool CsgoGcCoordinator::Impl::HandleInventory(const Packet &request) {
    if (server) {
        CMsgIncrementKillCountAttribute increment;
        if (request.inner_emsg != k_EMsgGC_IncrementKillCountAttribute || !increment.ParseFromString(request.body))
            return false;
        ForwardKill(increment);
        return true;
    }

    delivery = request.delivery;
    switch (request.inner_emsg) {
    case k_EMsgGCRequestInventoryRefresh: {
        // Pre-2014 clients explicitly request numeric attribute values.
        if (!CMsgRequestInventoryRefresh{}.ParseFromString(request.body))
            return false;
        inventory->SetOldProtocol(true);
        CMsgSOCacheSubscribed cache;
        inventory->BuildCacheSubscription(cache, config.m_level, false);
        Send(k_ESOMsg_CacheSubscribed, cache, &request);
        break;
    }
    case k_EMsgGCAdjustItemEquippedState: {
        CMsgAdjustItemEquippedState equip;
        if (!equip.ParseFromString(request.body) || !equip.has_new_slot() || equip.new_slot() > 65535 ||
            equip.new_class() > 65535)
            return false;
        Publish(inventory->EquipItem(equip.item_id(), equip.new_class(), equip.new_slot()));
        break;
    }
    case k_EMsgGCSetItemPositions: {
        CMsgSetItemPositions positions;
        if (!positions.ParseFromString(request.body))
            return false;
        std::vector<CMsgItemAcknowledged> acknowledgements;
        auto result = inventory->SetItemPositions(positions, acknowledgements);
        if (serverId)
            for (const auto &ack : acknowledgements)
                Acknowledge(ack);
        Publish(result);
        break;
    }
    case k_EMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest: {
        CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest query;
        CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockResponse response;
        if (!query.ParseFromString(request.body) ||
            !inventory->Preview(query.param_a(), *response.mutable_iteminfo()))
            return false;
        Send(k_EMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockResponse, response, &request);
        break;
    }
    case k_EMsgGCUseItemRequest: {
        CMsgUseItem use;
        if (!use.ParseFromString(request.body) || !use.item_id())
            return false;
        Publish(inventory->UseItem(use.item_id()));
        break;
    }
    case k_EMsgGCApplySticker: {
        CMsgApplySticker sticker;
        if (!sticker.ParseFromString(request.body) || !sticker.has_sticker_slot() ||
            sticker.sticker_slot() >= MaxStickers ||
            ((sticker.item_item_id() == 0) == (sticker.baseitem_defidx() == 0)) ||
            (sticker.sticker_item_id() && sticker.has_sticker_wear()))
            return false;
        Publish(sticker.sticker_item_id() ? inventory->ApplySticker(sticker) : inventory->ScrapeSticker(sticker));
        break;
    }
    case k_EMsgGCCasketItemLoadContents:
    case k_EMsgGCCasketItemAdd:
    case k_EMsgGCCasketItemExtract: {
        CMsgCasketItem item;
        if (!item.ParseFromString(request.body) || !item.casket_item_id())
            return false;
        if (request.inner_emsg == k_EMsgGCCasketItemAdd)
            Publish(inventory->CasketItemAdd(item.casket_item_id(), item.item_item_id()));
        else if (request.inner_emsg == k_EMsgGCCasketItemExtract)
            Publish(inventory->CasketItemExtract(item.casket_item_id(), item.item_item_id()));
        else {
            Publish(inventory->LoadCasketContents(item.casket_item_id()));
            CMsgGCItemCustomizationNotification notification;
            notification.set_request(k_EGCItemCustomizationNotification_CasketContents);
            notification.add_item_id(item.casket_item_id());
            Send(k_EMsgGCItemCustomizationNotification, notification, &request);
        }
        break;
    }
    default:
        return false;
    }
    return true;
}

} // namespace gbe::csgo
