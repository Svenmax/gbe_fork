/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "gc_tf2/tf2_item_handlers.h"
#include "dll/steam_game_coordinator.h"
#include "dll/settings.h"
#include "dll/network.h"
#include "gc_common/gc_msg_headers.h"
#include "gc_common/gc_item_codec.h"
#include "gc_common/gc_wire_envelope.h"
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>
#include <tf2/tf_gcmessages.pb.h>

using namespace gamecoordinator::tf2;

namespace gbe::tf2 {
namespace {
template <class T>
std::tuple<ProtoBufMsgHeader_t, CMsgProtoBufHeader, T, bool> parse_protomsg(const void *input, uint32 input_size)
{
    const char *p = reinterpret_cast<const char *>(input);
    const char *end = p + input_size;

    ProtoBufMsgHeader_t hdr{};
    CMsgProtoBufHeader protohdr;
    T protomsg;

    if (input_size < sizeof(ProtoBufMsgHeader_t))
        return { hdr, protohdr, protomsg, false };

    hdr = deser_var<ProtoBufMsgHeader_t>(p);

    if (hdr.m_cubProtoBufExtHdr > input_size - sizeof(ProtoBufMsgHeader_t))
        return { hdr, protohdr, protomsg, false };

    if (!protohdr.ParseFromArray(p, static_cast<int>(hdr.m_cubProtoBufExtHdr)))
        return { hdr, protohdr, protomsg, false };

    p += hdr.m_cubProtoBufExtHdr;

    int protomsg_size = static_cast<int>(end - p);
    if (!protomsg.ParseFromArray(p, protomsg_size))
        return { hdr, protohdr, protomsg, false };

    return { hdr, protohdr, protomsg, true };
}

struct ItemHandlers {
    Steam_Game_Coordinator &host;
    Settings &settings;
    Networking &network;

    void handle_set_item_pos(const void *input, uint32 input_size)
    {
        if (input_size < 30)
            return;

        const char *p = reinterpret_cast<const char *>(input);
        p += sizeof(GCMsgHdrEx_t) - sizeof(GCMsgHdr_t);
        uint64 item_id = deser_var<uint64>(p);
        uint32 inv_pos = deser_var<uint32>(p);
        PRINT_DEBUG("%llu %u", item_id, inv_pos);

        if (const Econ_Item *item = host.set_item_pos(item_id, inv_pos, true)) {
            host.notify_item_updated(settings.get_local_steam_id(), *item);
        }
    }

    void handle_delete_item(const void *input, uint32 input_size)
    {
        if (input_size < 26)
            return;

        const char *p = reinterpret_cast<const char *>(input);
        p += sizeof(GCMsgHdrEx_t) - sizeof(GCMsgHdr_t);
        uint64 item_id = deser_var<uint64>(p);
        PRINT_DEBUG("%llu", item_id);

        if (host.delete_item(item_id, true)) {
            host.notify_item_deleted(settings.get_local_steam_id(), item_id);
        }
    }

    void handle_motd_request(const void *input, uint32 input_size)
    {
        if (input_size < 24)
            return;

        const char *p = reinterpret_cast<const char *>(input);
        p += sizeof(GCMsgHdrEx_t) - sizeof(GCMsgHdr_t);
        uint32 last_req_time = deser_var<uint32>(p);
        uint16 language = deser_var<uint16>(p);
        PRINT_DEBUG("%u %u", last_req_time, language);

        uint32 msg_type = EGCItemMsg::k_EMsgGCMOTDRequestResponse;
        std::string message = gc::ItemCodec::LegacyHeader();
        uint16 num_entries = 0;
        ser_var<uint16>(message, num_entries);

        host.push_incoming_delayed(msg_type, message);
    }

    void handle_respawn(const void *input, uint32 input_size)
    {
        if (input_size < 19)
            return;

        auto gameserver_items_msg = new GameServer_Items_Messages();
        gameserver_items_msg->set_type(GameServer_Items_Messages::Request_Respawn);
        gameserver_items_msg->set_is_gc(true);

        Common_Message msg{};
        msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
        msg.set_source_id(settings.get_local_steam_id().ConvertToUint64());
        network.sendToAllGameservers(&msg, true);
    }

    void handle_set_item_style(const void *input, uint32 input_size)
    {
        if (input_size < 27)
            return;

        const char *p = reinterpret_cast<const char *>(input);
        p += sizeof(GCMsgHdrEx_t) - sizeof(GCMsgHdr_t);
        uint64 item_id = deser_var<uint64>(p);
        uint8 style = deser_var<uint8>(p);
        PRINT_DEBUG("%llu %u", item_id, style);

        for (Econ_Item &item : host.mutable_items()) {
            if (item.id != item_id)
                continue;

            item.style = style;
            host.save_items_to_file();

            auto inventory_msg = new GameServer_Items_Messages::ItemUpdate();
            inventory_msg->set_id(item_id);
            inventory_msg->set_style(style);

            auto gameserver_items_msg = new GameServer_Items_Messages();
            gameserver_items_msg->set_type(GameServer_Items_Messages::Request_UpdateItem);
            gameserver_items_msg->set_is_gc(true);
            gameserver_items_msg->set_allocated_item_update(inventory_msg);

            Common_Message msg{};
            msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
            msg.set_source_id(settings.get_local_steam_id().ConvertToUint64());
            network.sendToAll(&msg, true);

            host.notify_item_updated(settings.get_local_steam_id(), item);
            break;
        }
    }

    void handle_adjust_equip_state(const void *input, uint32 input_size)
    {
        auto [hdr, protohdr, protomsg, success] = parse_protomsg<CMsgAdjustItemEquippedState>(input, input_size);
        if (!success)
            return;

        uint64 item_id = protomsg.item_id();
        uint32 new_class_id = protomsg.new_class();
        uint32 new_slot_id = protomsg.new_slot();
        PRINT_DEBUG("%llu %u %u", item_id, new_class_id, new_slot_id);

        for (Econ_Item &item : host.mutable_items()) {
            if (item_id != UINT64_MAX && item.id == item_id) {
                item.equip_states.insert_or_assign(new_class_id, new_slot_id);
            } else {
                auto it = item.equip_states.find(new_class_id);
                if (it == item.equip_states.end() || it->second != new_slot_id)
                    continue;

                item.equip_states.erase(it);
            }

            auto inventory_msg = new GameServer_Items_Messages::ItemUpdate();
            inventory_msg->set_id(item.id);
            inventory_msg->set_has_equip_states(true);
            for (const auto &[class_id, slot_id] : item.equip_states) {
                auto new_state = inventory_msg->add_equip_states();
                new_state->set_class_id(class_id);
                new_state->set_slot_id(slot_id);
            }

            auto gameserver_items_msg = new GameServer_Items_Messages();
            gameserver_items_msg->set_type(GameServer_Items_Messages::Request_UpdateItem);
            gameserver_items_msg->set_is_gc(true);
            gameserver_items_msg->set_allocated_item_update(inventory_msg);

            Common_Message msg{};
            msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
            msg.set_source_id(settings.get_local_steam_id().ConvertToUint64());
            network.sendToAll(&msg, true);

            host.notify_item_updated(settings.get_local_steam_id(), item);
        }

        host.save_items_to_file();
    }

    void handle_set_multiple_item_pos(const void *input, uint32 input_size)
    {
        auto [hdr, protohdr, protomsg, success] = parse_protomsg<CMsgSetItemPositions>(input, input_size);
        if (!success)
            return;

        for (auto &entry : protomsg.item_positions()) {
            uint64 item_id = entry.item_id();
            uint32 inv_pos = entry.position();

            if (const Econ_Item *item = host.set_item_pos(item_id, inv_pos, true, false)) {
                host.notify_item_updated(settings.get_local_steam_id(), *item);
            }
        }

        host.save_items_to_file();
    }
};
} // namespace

void HandleItemMessage(Steam_Game_Coordinator &host, Settings &settings, Networking &network,
                       uint32 type, const void *data, uint32 size)
{
    if (host.is_server_gc())
        return;
    ItemHandlers handlers{host, settings, network};
    switch (type) {
        case EGCItemMsg::k_EMsgGCSetSingleItemPosition:
            PRINT_DEBUG("k_EMsgGCSetSingleItemPosition");
            handlers.handle_set_item_pos(data, size);
            break;
        case EGCItemMsg::k_EMsgGCDelete:
            PRINT_DEBUG("k_EMsgGCDelete");
            handlers.handle_delete_item(data, size);
            break;
        case EGCItemMsg::k_EMsgGCMOTDRequest:
            PRINT_DEBUG("k_EMsgGCMOTDRequest");
            handlers.handle_motd_request(data, size);
            break;
        case EGCItemMsg::k_EMsgGCRespawnPostLoadoutChange:
            PRINT_DEBUG("k_EMsgGCRespawnPostLoadoutChange");
            handlers.handle_respawn(data, size);
            break;
        case EGCItemMsg::k_EMsgGCSetItemStyle:
            PRINT_DEBUG("k_EMsgGCSetItemStyle");
            handlers.handle_set_item_style(data, size);
            break;
        case EGCItemMsg::k_EMsgGCAdjustItemEquippedState | gc::kProtoMask:
            PRINT_DEBUG("k_EMsgGCAdjustItemEquippedState");
            handlers.handle_adjust_equip_state(data, size);
            break;
        case EGCItemMsg::k_EMsgGCSetItemPositions | gc::kProtoMask:
            PRINT_DEBUG("k_EMsgGCSetItemPositions");
            handlers.handle_set_multiple_item_pos(data, size);
            break;
        default:
            break;
    }
}
} // namespace gbe::tf2
