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

#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_msg_headers.h"
#include "gc_common/gc_wire_envelope.h"
#include "dota2/dota_gc_coordinator.h"
#include "gc_common/gc_item_codec.h"
#include "gc_tf2/tf2_item_handlers.h"
#include "gc_csgo/csgo_gc_coordinator.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <steammessages.pb.h>

namespace {

constexpr uint32 kAppIdDota2 = 570u;

void GcDebugLog(const char *scope, const char *fmt, ...)
{
    const char *log_scope = scope ? scope : "GC";
    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, log_scope))
        return;

    va_list args;
    va_start(args, fmt);
    ::gbe::diag::LogV(::gbe::diag::Level::Debug, nullptr, nullptr, log_scope, fmt, args);
    va_end(args);
}

void PostGcMessageAvailableCallback(SteamCallBacks *primary_callbacks, bool is_server_gc, uint32 message_size)
{
    GCMessageAvailable_t data{};
    data.m_nMessageSize = message_size;
    if (primary_callbacks) {
        primary_callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0);
    }

    // Source / Source 2 `gcsdk::CGCClient` constructs `m_CallbackGCMessageAvailable` via `STEAM_CALLBACK`
    // (`bGameserver = false`) before `CGCClient::BInit` sets `k_ECallbackFlagsGameServer`, so Listen Server
    // `server.dll`'s `OnGCMessageAvailable` listener resides in `callbacks_client` rather than `callbacks_server`.
    // Mirroring server GC notifications to `callbacks_client` (deduplicated per frame) wakes `server.dll`
    // immediately instead of stalling 10-15s in `DOTA_GAMERULES_STATE_INIT` (`bIsPreloading=1`).
    if (is_server_gc) {
        Steam_Client *sc = get_steam_client();
        if (sc && sc->callbacks_client && sc->callbacks_client != primary_callbacks && sc->IsUserLogIn()) {
            sc->callbacks_client->addCBResult(data.k_iCallback, &data, sizeof(data), 0.0, true);
        }
    }
}

bool ShouldTraceGcProtoBoundary(uint32 masked_emsg) noexcept
{
    switch (masked_emsg) {
        case 24u:
        case 4005u:
        case 4511u:
        case 7034u:
        case 7450u:
        case 7451u:
            return true;
        default:
            return false;
    }
}

void LogGcProtoBoundary(const char *scope, const char *direction, const void *self, bool is_server, uint32 masked_emsg, const void *data, uint32 size)
{
    if (!scope || !direction || !data || size < sizeof(ProtoBufMsgHeader_t) || !ShouldTraceGcProtoBoundary(masked_emsg))
        return;

    if (!::gbe::diag::IsEnabled(::gbe::diag::Level::Debug, scope))
        return;

    const auto *bytes = static_cast<const uint8 *>(data);
    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));
    CMsgProtoBufHeader protohdr;
    if (hdr.m_cubProtoBufExtHdr > size - sizeof(hdr) ||
        !protohdr.ParseFromArray(bytes + sizeof(hdr), static_cast<int>(hdr.m_cubProtoBufExtHdr))) {
        GcDebugLog(scope, "%s this=%p is_server=%u emsg=%u size=%u parse=0", direction, self, is_server ? 1u : 0u, masked_emsg, size);
        return;
    }
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    GcDebugLog(
        scope,
        "%s this=%p is_server=%u emsg=%u size=%u ext=%u body=%zu has_job_src=%u job_src=%llu has_job_tgt=%u job_tgt=%llu client_steam_id=%llu session=%d app_id=%u",
        direction,
        self,
        is_server ? 1u : 0u,
        masked_emsg,
        size,
        hdr.m_cubProtoBufExtHdr,
        static_cast<size_t>(size - body_offset),
        protohdr.has_job_id_source() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_source() ? protohdr.job_id_source() : 0ull),
        protohdr.has_job_id_target() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_target() ? protohdr.job_id_target() : 0ull),
        static_cast<unsigned long long>(protohdr.has_client_steam_id() ? protohdr.client_steam_id() : 0ull),
        protohdr.has_client_session_id() ? protohdr.client_session_id() : 0,
        protohdr.has_source_app_id() ? protohdr.source_app_id() : 0u);
}

} // namespace

bool Steam_Game_Coordinator::gc_enabled()
{
    if (gc_profile == GC_PROFILE_DOTA2)
        return settings && settings->get_local_game_id().AppID() == kAppIdDota2;
    if (gc_profile == GC_PROFILE_CSGO)
        return settings && gbe::csgo::SupportsApp(settings->get_local_game_id().AppID());

    return (gc_version >= GC_MIN_VERSION && gc_profile != GC_PROFILE_INVALID);
}

gbe::dota::DotaGcCoordinator &Steam_Game_Coordinator::ensure_dota_gc()
{
    if (!dota_gc_)
        dota_gc_ = std::make_unique<gbe::dota::DotaGcCoordinator>(*this, settings, network, callbacks, is_server);
    return *dota_gc_;
}

Steam_GameServer_Items *Steam_Game_Coordinator::server_items()
{
    return get_steam_client()->steam_gameserver_items;
}

void Steam_Game_Coordinator::parse_gc_config()
{
    gc_profile = GC_PROFILE_INVALID;
    gc_version = 0;

    std::string file_path = Local_Storage::get_game_settings_path() + gc_config_file;
    nlohmann::json gc_json;
    is_portal2 = false;
    if (local_storage->load_json(file_path, gc_json)) {
        try {
            std::string gc_profile_name = gc_json.value("gc_profile", std::string());
            std::transform(gc_profile_name.begin(), gc_profile_name.end(), gc_profile_name.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (gc_profile_name == "tf2") {
                gc_profile = GC_PROFILE_TF2;
            } else if (gc_profile_name == "dota2" || gc_profile_name == "dota") {
                gc_profile = GC_PROFILE_DOTA2;
            } else if (gc_profile_name == "csgo" || gc_profile_name == "cs2") {
                gc_profile = GC_PROFILE_CSGO;
            } else if (gc_profile_name == "portal2") {
                gc_profile = GC_PROFILE_TF2;
                is_portal2 = true;
            } else {
                gc_profile = GC_PROFILE_INVALID;
            }

            gc_version = gc_json.value("gc_version", 0);
        } catch (const std::exception &e) {
            PRINT_DEBUG("error parsing GC config: %s", e.what());
            is_portal2 = false;
            gc_version = 0;
            gc_profile = GC_PROFILE_INVALID;
        }
    }

    if (gc_profile == GC_PROFILE_INVALID) {
        const uint32 app_id = settings->get_local_game_id().AppID();
        if (app_id == kAppIdDota2) {
            gc_profile = GC_PROFILE_DOTA2;
            GcDebugLog("GC_CONFIG", "fell back to Dota2 GC profile for app %u", app_id);
        } else if (gbe::csgo::SupportsApp(app_id)) {
            gc_profile = GC_PROFILE_CSGO;
            GcDebugLog("GC_CONFIG", "fell back to CSGO GC profile for app %u", app_id);
        }
    }
}

void Steam_Game_Coordinator::push_incoming_delayed(uint32 type, std::string body, double delay, std::function<void()> ready)
{
    using Clock = gbe::gc::MessageQueue::Clock;
    const auto duration = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(delay));
    messages_.Schedule(type, std::move(body), Clock::now() + duration, std::move(ready));
}

void Steam_Game_Coordinator::push_incoming_immediate(uint32 type, const std::string &body,
                                              std::function<void()> ready, std::function<void()> retrieved)
{
    messages_.Push(type, body, std::move(ready), std::move(retrieved));
}

void Steam_Game_Coordinator::clear_message_queues()
{
    messages_.Clear();
}

std::pair<size_t, size_t> Steam_Game_Coordinator::discard_queued_messages_if(const std::function<bool(uint32)> &pred)
{
    return messages_.Discard(pred);
}

bool Steam_Game_Coordinator::has_queued_incoming_emsg(uint32 type) const
{
    return messages_.Contains(type);
}

bool Steam_Game_Coordinator::peek_front_incoming_message(uint32 *type, uint32 *size) const
{
    return messages_.Peek(type, size);
}

gbe::gc::ItemCodec Steam_Game_Coordinator::item_codec() const
{
    return {settings->get_local_steam_id(), settings->get_local_game_id().AppID(), gc_version,
            is_portal2, gc_profile != GC_PROFILE_DOTA2};
}

std::string Steam_Game_Coordinator::build_gc_protomsg_header(uint32 type)
{
    return item_codec().ProtoHeader(type);
}

std::string Steam_Game_Coordinator::serialize_item_to_gcprotobuf(const Econ_Item &item, CSteamID owner)
{
    return item_codec().ProtoItem(item, owner);
}

void Steam_Game_Coordinator::callback_client_welcome()
{
    if (!gc_initialized)
        return;

    auto packet = item_codec().ClientWelcome();
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_server_welcome()
{
    if (!gc_initialized)
        return;

    auto packet = item_codec().ServerWelcome();
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_items_received(CSteamID steam_id, const std::vector<Econ_Item> &items)
{
    if (!gc_initialized)
        return;

    if (dota_gc_ && dota_gc_->OnItemsReceived(steam_id, items))
        return;

    auto packet = item_codec().ItemsReceived(steam_id, items);
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_items_removed(CSteamID steam_id)
{
    if (!gc_initialized)
        return;

    if (dota_gc_ && dota_gc_->ShouldSuppressItemsRemoved(steam_id))
        return;

    auto packet = item_codec().ItemsRemoved(steam_id);
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_item_updated(CSteamID steam_id, const Econ_Item &item)
{
    if (!gc_initialized)
        return;

    auto packet = item_codec().ItemUpdated(steam_id, item);
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_item_deleted(CSteamID steam_id, uint64 item_id)
{
    if (!gc_initialized)
        return;

    auto packet = item_codec().ItemDeleted(steam_id, item_id);
    push_incoming_delayed(packet.type, std::move(packet.body));
}

void Steam_Game_Coordinator::callback_respawn_request(CSteamID steam_id, double delay)
{
    if (!gc_initialized)
        return;

    auto packet = item_codec().RespawnRequest(steam_id);
    push_incoming_delayed(packet.type, std::move(packet.body), delay);
}

void Steam_Game_Coordinator::steam_network_callback(void *object, Common_Message *msg)
{
    auto inst = static_cast<Steam_Game_Coordinator *>(object);
    inst->network_callback(msg);
}

void Steam_Game_Coordinator::steam_run_every_runcb(void *object)
{
    auto *steam_gamecoordinator = static_cast<Steam_Game_Coordinator *>(object);
    steam_gamecoordinator->RunCallbacks();
}

Steam_Game_Coordinator::Steam_Game_Coordinator(class Settings *settings, class Networking *network, class Local_Storage *local_storage, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb, bool is_server)
{
    this->settings = settings;
    this->network = network;
    this->local_storage = local_storage;
    this->callbacks = callbacks;
    this->run_every_runcb = run_every_runcb;
    this->is_server = is_server;

    this->network->setCallback(CALLBACK_ID_GAMESERVER_ITEMS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_FRIEND_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->setCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->run_every_runcb->add(&Steam_Game_Coordinator::steam_run_every_runcb, this);

    parse_gc_config();

    if (gc_profile == GC_PROFILE_DOTA2) {
        ensure_dota_gc();
        GcDebugLog(
            "GC_INIT",
            "eagerly initializing Dota2 GC from constructor this=%p is_server=%u",
            static_cast<void *>(this),
            this->is_server ? 1u : 0u
        );
        initialize_gc();
    }
}

Steam_Game_Coordinator::~Steam_Game_Coordinator()
{
    this->network->rmCallback(CALLBACK_ID_GAMESERVER_ITEMS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_FRIEND_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->network->rmCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Game_Coordinator::steam_network_callback, this);
    this->run_every_runcb->remove(&Steam_Game_Coordinator::steam_run_every_runcb, this);
}

void Steam_Game_Coordinator::initialize_gc()
{
    if (gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }

    if (!gc_enabled() || gc_initialized)
        return;

    gc_initialized = true;

    if (gc_profile == GC_PROFILE_DOTA2) {
        ensure_dota_gc().OnInitialize();
        GcDebugLog("GC_INIT", "initialized Dota2 GC profile for app %u", settings->get_local_game_id().AppID());
        return;
    }

    if (gc_profile == GC_PROFILE_CSGO) {
        csgo_gc_ = std::make_unique<gbe::csgo::CsgoGcCoordinator>(*this, *settings, *network, *local_storage);
        GcDebugLog("GC_INIT", "initialized CSGO GC profile for app %u", settings->get_local_game_id().AppID());
        return;
    }

    if (is_server) {
        callback_server_welcome();
    } else {
        callback_client_welcome();

        const auto &items = load_items_from_file();
        callback_items_received(settings->get_local_steam_id(), items);
    }

    if (gc_version >= 20110414) {
        messages_.WaitForWelcome();
    }
}

void Steam_Game_Coordinator::shutdown_gc()
{
    if (!gc_initialized)
        return;

    GcDebugLog(
        "GC_INIT",
        "shutdown GC this=%p is_server=%u profile=%u pending_size=%zu incoming_size=%zu",
        static_cast<void *>(this),
        is_server ? 1u : 0u,
        static_cast<uint32>(gc_profile),
        messages_.Sizes().first,
        messages_.Sizes().second
    );

    csgo_gc_.reset();
    inventory_.Reset();
    messages_.Reset();
    if (dota_gc_) {
        dota_gc_->OnShutdown();
    }
    gc_initialized = false;
}

void Steam_Game_Coordinator::on_app_id_updated()
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }
    if (!gc_initialized && gc_profile == GC_PROFILE_DOTA2) {
        initialize_gc();
    }
}

void Steam_Game_Coordinator::on_gc_interface_requested()
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }
    if (gc_profile == GC_PROFILE_DOTA2) {
        ensure_dota_gc().MaybePrimeServerWelcomeFromCache("gc_interface_request");
    }
}

void Steam_Game_Coordinator::post_message_available_callback(uint32 message_size)
{
    PostGcMessageAvailableCallback(callbacks, is_server, message_size);
}

void Steam_Game_Coordinator::on_client_connected(CSteamID steam_id)
{
    if (!steam_id.BIndividualAccount())
        return;

    if (!gc_initialized && gc_profile == GC_PROFILE_INVALID) {
        parse_gc_config();
    }
    if (!gc_initialized && gc_profile == GC_PROFILE_CSGO) {
        initialize_gc();
    }

    if (csgo_gc_)
        return csgo_gc_->OnClientConnected(steam_id.ConvertToUint64());

    if (dota_gc_ && !dota_gc_->OnClientConnected(steam_id, gc_initialized))
        return;

    if (gc_initialized) {
        request_user_items(steam_id, generate_steam_api_call_id(), true);
    }
}

void Steam_Game_Coordinator::on_client_disconnected(CSteamID steam_id)
{
    if (!steam_id.BIndividualAccount())
        return;

    if (csgo_gc_)
        return csgo_gc_->OnClientDisconnected(steam_id.ConvertToUint64());

    const bool suppress_user_item_unsubscribe = dota_gc_ && dota_gc_->OnClientDisconnected(steam_id);
    if (!suppress_user_item_unsubscribe)
        remove_user_items(steam_id);
}

EGCResults Steam_Game_Coordinator::SendMessage_( uint32 unMsgType, const void *pubData, uint32 cubData )
{
    PRINT_DEBUG("0x%08X %u len %u", unMsgType, (~protobuf_mask) & unMsgType, cubData);
    GcDebugLog("GC_SEND", "outer_emsg=%u len=%u", gbe::gc::MaskEMsg(unMsgType), cubData);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if ((unMsgType & protobuf_mask) != 0) {
        LogGcProtoBoundary(
            "GC_SEND_HEADER",
            "send",
            static_cast<const void *>(this),
            is_server,
            gbe::gc::MaskEMsg(unMsgType),
            pubData,
            cubData
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            gbe::gc::GcDecodedPacket tap_pkt{};
            if (gbe::gc::MaskEMsg(unMsgType) == gbe::gc::kEMsgClientToGC &&
                gbe::gc::DecodeWrappedClientToGcPacket(app_id, local_sid, pubData, cubData, tap_pkt)) {
                gbe::diag::RecordGcPacket(
                    gbe::diag::PacketDir::SendToGc, is_server, static_cast<const void *>(this),
                    tap_pkt.delivery.app_id, tap_pkt.inner_emsg, true,
                    tap_pkt.has_source_job, tap_pkt.source_job_id,
                    tap_pkt.body.data(), tap_pkt.body.size());
            } else if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, unMsgType, pubData, cubData, tap_pkt)) {
                gbe::diag::RecordGcPacket(
                    gbe::diag::PacketDir::SendToGc, is_server, static_cast<const void *>(this),
                    app_id, tap_pkt.inner_emsg, false,
                    tap_pkt.has_source_job, tap_pkt.source_job_id,
                    tap_pkt.body.data(), tap_pkt.body.size());
            }
        }
    }

    if (!gc_initialized && (gc_profile == GC_PROFILE_DOTA2 || gc_profile == GC_PROFILE_CSGO)) {
        GcDebugLog("GC_SEND", "initializing GC lazily for profile=%u", static_cast<uint32>(gc_profile));
        initialize_gc();
    }

    if (!gc_initialized) {
        GcDebugLog("GC_SEND", "gc not initialized, swallowing msg=%u", gbe::gc::MaskEMsg(unMsgType));
        return k_EGCResultOK;
    }

    if (dota_gc_ && dota_gc_->HandleMessage(unMsgType, pubData, cubData)) {
        GcDebugLog("GC_SEND", "handled by Dota2 GC coordinator msg=%u", gbe::gc::MaskEMsg(unMsgType));
        return k_EGCResultOK;
    }

    if (csgo_gc_) {
        csgo_gc_->HandleMessage(unMsgType, pubData, cubData);
        return k_EGCResultOK;
    }

    gbe::tf2::HandleItemMessage(*this, *settings, *network, unMsgType, pubData, cubData);
    return k_EGCResultOK;
}

bool Steam_Game_Coordinator::IsMessageAvailable(uint32 *size)
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (gc_initialized && messages_.Peek(nullptr, size))
        return true;
    *size = 0;
    return false;
}

EGCResults Steam_Game_Coordinator::RetrieveMessage(uint32 *type, void *dest, uint32 capacity, uint32 *size)
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (!gc_initialized || !messages_.Peek(nullptr, nullptr)) {
        *size = 0;
        return k_EGCResultNoMessage;
    }
    using Queue = gbe::gc::MessageQueue;
    switch (messages_.Read(*type, dest, capacity, *size, Queue::Clock::now())) {
        case Queue::ReadResult::Delivered: return k_EGCResultOK;
        case Queue::ReadResult::BufferTooSmall: return k_EGCResultBufferTooSmall;
        default: return k_EGCResultNoMessage;
    }
}

void Steam_Game_Coordinator::trace_received(uint32 type, const std::string &body)
{
    const uint32 outsize = static_cast<uint32>(body.size());
    GcDebugLog("GC_RETRIEVE", "returned_emsg=%u this=%p size=%u", gbe::gc::MaskEMsg(type),
               static_cast<void *>(this), outsize);
    if ((type & protobuf_mask) != 0) {
        LogGcProtoBoundary(
            "GC_RETRIEVE_HEADER",
            "recv",
            static_cast<const void *>(this),
            is_server,
            gbe::gc::MaskEMsg(type),
            body.data(),
            outsize
        );

        if (gbe::diag::IsPacketRecorderEnabled() && settings) {
            const uint32 app_id = settings->get_local_game_id().AppID();
            const uint64 local_sid = settings->get_local_steam_id().ConvertToUint64();
            std::string inner_frame;
            if (gbe::gc::MaskEMsg(type) == gbe::gc::kEMsgClientFromGC &&
                gbe::gc::ExtractWrappedClientFromGcPayload(body, 0u, inner_frame) &&
                inner_frame.size() >= 8u) {
                uint32 inner_raw_emsg = 0;
                std::memcpy(&inner_raw_emsg, inner_frame.data(), sizeof(inner_raw_emsg));
                gbe::gc::GcDecodedPacket tap_pkt{};
                if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, inner_raw_emsg,
                                                  inner_frame.data(), static_cast<uint32>(inner_frame.size()), tap_pkt)) {
                    gbe::diag::RecordGcPacket(
                        gbe::diag::PacketDir::RecvFromGc, is_server, static_cast<const void *>(this),
                        app_id, tap_pkt.inner_emsg, true,
                        tap_pkt.has_target_job, tap_pkt.target_job_id,
                        tap_pkt.body.data(), tap_pkt.body.size());
                }
            } else {
                gbe::gc::GcDecodedPacket tap_pkt{};
                if (gbe::gc::DecodeDirectGcPacket(app_id, local_sid, type,
                                                  body.data(), outsize, tap_pkt)) {
                    gbe::diag::RecordGcPacket(
                        gbe::diag::PacketDir::RecvFromGc, is_server, static_cast<const void *>(this),
                        app_id, tap_pkt.inner_emsg, false,
                        tap_pkt.has_target_job, tap_pkt.target_job_id,
                        tap_pkt.body.data(), tap_pkt.body.size());
                }
            }
        }
    }

}

void Steam_Game_Coordinator::network_callback(Common_Message *msg)
{
    if (msg->source_id() == settings->get_local_steam_id().ConvertToUint64())
        return;

    if (gc_profile == GC_PROFILE_CSGO &&
        (msg->has_low_level() || (msg->has_gameserver_items_messages() && msg->gameserver_items_messages().is_gc()))) {
        if (csgo_gc_)
            csgo_gc_->OnNetworkMessage(*msg);
        return;
    }

    if (msg->has_gameserver_items_messages()) {
        switch (msg->gameserver_items_messages().type()) {
            case GameServer_Items_Messages::Request_Inventory:
                network_callback_inventory_request(msg);
                break;
            case GameServer_Items_Messages::Response_Inventory:
                network_callback_inventory_response(msg);
                break;
            case GameServer_Items_Messages::Request_UpdateItem:
                network_callback_item_update(msg);
                break;
            case GameServer_Items_Messages::Request_DeleteItem:
                network_callback_item_deletion(msg);
                break;
            case GameServer_Items_Messages::Request_Respawn:
                network_callback_respawn_request(msg);
                break;
            default:
                PRINT_DEBUG("unhandled type %i", (int)msg->gameserver_items_messages().type());
                break;
        }
    } else if (msg->has_friend_messages()) {
        if (dota_gc_ && gc_initialized && dota_gc_->HandleFriendMessage(msg))
            return;
    } else if (msg->has_steam_messages()) {
        if (dota_gc_ && gc_initialized && dota_gc_->HandleSteamMessage(msg))
            return;
    } else if (msg->has_low_level()) {
        if (!is_server && gc_initialized) {
            CSteamID user_steamid;
            user_steamid.SetFromUint64(msg->source_id());

            if (user_steamid.BIndividualAccount()) {
                switch (msg->low_level().type()) {
                    case Low_Level::CONNECT:
                        request_user_items(user_steamid, generate_steam_api_call_id(), true);
                        break;
                    case Low_Level::DISCONNECT:
                        remove_user_items(user_steamid);
                        if (dota_gc_) {
                            dota_gc_->OnPeerLowLevelDisconnect();
                        }
                        break;
                }
            }
        }
    }
}

void Steam_Game_Coordinator::RunCallbacks()
{
    if (!gc_initialized)
        return;

    if (dota_gc_)
        dota_gc_->OnRunCallbacks();
    if (csgo_gc_)
        csgo_gc_->OnRunCallbacks();
    messages_.Poll(gbe::gc::MessageQueue::Clock::now());

    for (const auto &request : inventory_.Expire()) {
        if (!request.is_gc)
            server_items()->callback_items_received(request.steam_id, inventory_.Local().size(),
                                                    request.steam_api_call, false);
    }
}
