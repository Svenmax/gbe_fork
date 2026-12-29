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

namespace gbe::gc {
std::string ItemCodec::LegacyHeader(JobID_t target_job, JobID_t source_job)
{
    std::string message;
    GCMsgHdrEx_t hdr{};
    hdr.m_nHdrVersion = 1;
    hdr.m_JobIDTarget = target_job;
    hdr.m_JobIDSource = source_job;
    ser_var<GCMsgHdrEx_t>(message, hdr);
    return message.substr(sizeof(GCMsgHdr_t));
}

std::string ItemCodec::ProtoHeader(uint32 msg_type, JobID_t target_job, JobID_t source_job) const
{
    std::string message;
    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = msg_type;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(client_id.ConvertToUint64());
    protohdr.set_client_session_id(1);
    protohdr.set_source_app_id(app_id);
    protohdr.set_job_id_source(source_job);
    protohdr.set_job_id_target(target_job);
    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());

    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    message += protohdr.SerializeAsString();

    return message;
}

std::string ItemCodec::LegacyItem(const Econ_Item &item, CSteamID steam_id) const
{
    std::string message;

    ser_var<uint64>(message, item.id);
    ser_var<uint32>(message, steam_id.GetAccountID());
    ser_var<uint16>(message, item.def);
    ser_var<uint8>(message, item.level);
    ser_var<uint8>(message, item.quality);
    ser_var<uint32>(message, item.inv_pos);
    ser_var<uint32>(message, item.quantity);

    if (gc_version >= 20100428) {
        ser_varstring(message, item.custom_name);

        if (gc_version >= 20100930) {
            ser_var<uint8>(message, item.flags);

            if (gc_version >= 20101027) {
                ser_var<uint8>(message, item.origin);
                ser_varstring(message, item.custom_desc);
                ser_var<bool>(message, item.in_use);
            }
        }
    }

    ser_var<uint16>(message, static_cast<uint16>(item.attributes.size()));

    for (const Econ_Item_Attribute &attr : item.attributes) {
        ser_var<uint16>(message, attr.def);
        ser_var<float>(message, attr.value);
    }

    if (gc_version >= 20101217) {
        ser_var<uint64>(message, item.original_id);
    }

    return message;
}

std::string ItemCodec::ProtoItem(const Econ_Item &item, CSteamID steam_id) const
{
    CSOEconItem proto_item;
    proto_item.set_id(item.id);
    proto_item.set_account_id(steam_id.GetAccountID());
    proto_item.set_inventory(item.inv_pos);
    proto_item.set_def_index(item.def);
    proto_item.set_quantity(item.quantity);
    proto_item.set_level(item.level);
    proto_item.set_quality(item.quality);
    proto_item.set_flags(item.flags);
    proto_item.set_origin(item.origin);

    if (!item.custom_name.empty())
        proto_item.set_custom_name(item.custom_name);

    if (!item.custom_desc.empty())
        proto_item.set_custom_desc(item.custom_desc);

    proto_item.set_in_use(item.in_use);
    proto_item.set_style(item.style);
    proto_item.set_original_id(item.original_id);

    // Official Dota 2 CSOEconItem wire never emits TF2 contains_equipped_state / _v2 (fields 17/19).
    if (include_equip_flags && !item.equip_states.empty()) {
        proto_item.set_contains_equipped_state(true);
        proto_item.set_contains_equipped_state_v2(true);
    }

    for (const auto &[class_id, slot_id] : item.equip_states) {
        auto proto_equip = proto_item.add_equipped_state();
        proto_equip->set_new_class(class_id);
        proto_equip->set_new_slot(slot_id);
    }

    for (const Econ_Item_Attribute &attr : item.attributes) {
        auto proto_attr = proto_item.add_attribute();
        proto_attr->set_def_index(attr.def);
        if (!is_portal2 && !attr.value_bytes.empty()) {
            proto_attr->set_value_bytes(attr.value_bytes);
        } else if (gc_version < 20130319 || is_portal2) {
            uint32 value;
            memcpy(&value, &attr.value, sizeof(uint32));
            proto_attr->set_value(value);
        } else {
            proto_attr->set_value_bytes(attr.value_bytes);
        }
    }

    return proto_item.SerializeAsString();
}

ItemPacket ItemCodec::ClientWelcome() const
{
    uint32 msg_type = EGCBaseClientMsg::k_EMsgGCClientWelcome | kProtoMask;
    std::string message = ProtoHeader(msg_type);

    CMsgClientWelcome protomsg;
    protomsg.set_version(0);

    message += protomsg.SerializeAsString();
    return {msg_type, std::move(message)};
}

ItemPacket ItemCodec::ServerWelcome() const
{
    uint32 msg_type = EGCBaseClientMsg::k_EMsgGCServerWelcome | kProtoMask;
    std::string message = ProtoHeader(msg_type);

    CMsgServerWelcome protomsg;
    protomsg.set_min_allowed_version(0);
    protomsg.set_active_version(0);

    message += protomsg.SerializeAsString();
    return {msg_type, std::move(message)};
}

ItemPacket ItemCodec::ItemsReceived(CSteamID steam_id, const std::vector<Econ_Item> &items) const
{
    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheSubscribed;
        std::string message = LegacyHeader();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint16 num_types = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint16>(message, num_types);

        uint32 object_type = 1;
        uint16 num_objects = static_cast<uint16>(items.size());

        ser_var<uint32>(message, object_type);
        ser_var<uint16>(message, num_objects);

        for (const Econ_Item &item : items) {
            message.append(LegacyItem(item, steam_id));
        }

        return {msg_type, std::move(message)};
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheSubscribed | kProtoMask;
        std::string message = ProtoHeader(msg_type);

        CMsgSOCacheSubscribed protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        auto objects = protomsg.add_objects();
        objects->set_type_id(1);

        for (const Econ_Item &item : items) {
            objects->add_object_data(ProtoItem(item, steam_id));
        }

        message += protomsg.SerializeAsString();
        return {msg_type, std::move(message)};
    }
}

ItemPacket ItemCodec::ItemsRemoved(CSteamID steam_id) const
{
    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheUnsubscribed;
        std::string message = LegacyHeader();
        ser_var<uint64>(message, steam_id.ConvertToUint64());

        return {msg_type, std::move(message)};
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_CacheUnsubscribed | kProtoMask;
        std::string message = ProtoHeader(msg_type);

        CMsgSOCacheUnsubscribed protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());

        message += protomsg.SerializeAsString();
        return {msg_type, std::move(message)};
    }
}

ItemPacket ItemCodec::ItemUpdated(CSteamID steam_id, const Econ_Item &item) const
{
    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_Update;
        std::string message = LegacyHeader();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint32 object_type = 1;
        uint8 num_fields = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint32>(message, object_type);
        ser_var<uint64>(message, item.id);
        ser_var<uint8>(message, num_fields);

        uint8 field_idx = 5;
        ser_var<uint8>(message, field_idx);
        ser_var<uint32>(message, item.inv_pos);

        if (gc_version >= 20101027) {
            ser_var<bool>(message, item.in_use);
        }

        return {msg_type, std::move(message)};
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_Update | kProtoMask;
        std::string message = ProtoHeader(msg_type);

        CMsgSOSingleObject protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        protomsg.set_type_id(1);
        protomsg.set_object_data(ProtoItem(item, steam_id));

        message += protomsg.SerializeAsString();
        return {msg_type, std::move(message)};
    }
}

ItemPacket ItemCodec::ItemDeleted(CSteamID steam_id, uint64 item_id) const
{
    if (gc_version < 20110414) {
        uint32 msg_type = ESOMsg::k_ESOMsg_Destroy;
        std::string message = LegacyHeader();

        uint64 owner_id = steam_id.ConvertToUint64();
        uint32 object_type = 1;

        ser_var<uint64>(message, owner_id);
        ser_var<uint32>(message, object_type);
        ser_var<uint64>(message, item_id);

        return {msg_type, std::move(message)};
    } else {
        uint32 msg_type = ESOMsg::k_ESOMsg_Destroy | kProtoMask;
        std::string message = ProtoHeader(msg_type);

        CMsgSOSingleObject protomsg;
        protomsg.set_owner(steam_id.ConvertToUint64());
        protomsg.set_type_id(1);

        CSOEconItem proto_item;
        proto_item.set_id(item_id);
        protomsg.set_object_data(proto_item.SerializeAsString());

        message += protomsg.SerializeAsString();
        return {msg_type, std::move(message)};
    }
}

ItemPacket ItemCodec::RespawnRequest(CSteamID steam_id) const
{
    uint32 msg_type = EGCItemMsg::k_EMsgGCRespawnPostLoadoutChange;
    std::string message = LegacyHeader();
    ser_var<uint64>(message, steam_id.ConvertToUint64());

    return {msg_type, std::move(message)};
}

} // namespace gbe::gc
