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

#ifndef __INCLUDED_STEAM_GAME_COORDINATOR_H__
#define __INCLUDED_STEAM_GAME_COORDINATOR_H__

#include "base.h"
#include "econ_item.h"
#include <functional>
#include <memory>
#include <utility>

class Steam_User_Items;
class Steam_GameServer_Items;
struct GCMsgHdr_t;
struct GCMsgHdrEx_t;
struct ProtoBufMsgHeader_t;
class CMsgProtoBufHeader;

namespace gbe {
namespace dota {
class DotaGcCoordinator;
} // namespace dota
} // namespace gbe

class Steam_Game_Coordinator :
public ISteamGameCoordinator
{
    static constexpr const auto items_user_file = "items.json";
    static constexpr const auto gc_config_file = "gc.json";
    constexpr const static uint32 protobuf_mask = 0x80000000;

    class Settings *settings{};
    class Networking *network{};
    class Local_Storage *local_storage{};
    class SteamCallBacks *callbacks{};
    class RunEveryRunCB *run_every_runcb{};
    bool is_server{};

    struct GC_Message
    {
        uint32 msg_type{};
        std::string msg_body;
        std::chrono::high_resolution_clock::time_point created{};
        double post_in{};
        uint64 sequence{};
        std::function<void()> on_ready;
        // Runs only after a successful copy and pop, never on discard or buffer retry.
        std::function<void()> on_retrieved;
    };

    std::vector<GC_Message> pending_messages;
    std::queue<GC_Message> incoming_messages;
    uint64 pending_message_sequence{};

    enum GC_Profile
    {
        GC_PROFILE_INVALID = 0,
        GC_PROFILE_TF2,
        GC_PROFILE_DOTA2,
        GC_PROFILE_CSGO,
    };

    int gc_version{};
    GC_Profile gc_profile{};
    bool is_portal2{};
    bool gc_initialized{};
    bool delay_init{};
    bool welcome_received{};
    std::chrono::high_resolution_clock::time_point welcome_time{};

    std::unique_ptr<gbe::dota::DotaGcCoordinator> dota_gc_;

    std::vector<Econ_Item> items;
    bool items_loaded{};

    struct RequestInventory
    {
        std::chrono::high_resolution_clock::time_point created{};
        CSteamID steam_id{};
        SteamAPICall_t steam_api_call{};
        bool is_gc{};
    };

    std::map<CSteamID, std::vector<Econ_Item>> all_user_items;
    std::vector<RequestInventory> pending_items_requests;

    bool gc_enabled();
    Steam_User_Items *client_items();
    Steam_GameServer_Items *server_items();
    void parse_gc_config();
    bool is_welcome_message(const GC_Message &message);
    void apply_ready_hook(GC_Message &message);
    void push_incoming(uint32 msg_type, const std::string &message, double delay = 0.1, std::function<void()> on_ready = {});
    void push_incoming_now(uint32 msg_type, const std::string &message, std::function<void()> on_ready = {},
                           std::function<void()> on_retrieved = {});

    std::string build_msg_header(JobID_t target_job = k_GIDNil, JobID_t source_job = k_GIDNil);
    GCMsgHdrEx_t parse_msg_header(const char *&p);
    std::string build_protomsg_header(uint32 msg_type, JobID_t target_job = k_GIDNil, JobID_t source_job = k_GIDNil);
    template <class T>
    std::tuple<ProtoBufMsgHeader_t, CMsgProtoBufHeader, T, bool> parse_protomsg(const void *input, uint32 input_size);
    uint64 item_id_local_to_network(uint64 item_id);
    uint64 item_id_network_to_local(uint64 item_id);
    std::string item_to_gcstruct(const Econ_Item &item, CSteamID steam_id);
    std::string item_to_gcprotobuf(const Econ_Item &item, CSteamID steam_id);

    void handle_set_item_pos(const void *input, uint32 input_size);
    void handle_delete_item(const void *input, uint32 input_size);
    void handle_motd_request(const void *input, uint32 input_size);
    void handle_respawn(const void *input, uint32 input_size);
    void handle_set_item_style(const void *input, uint32 input_size);
    void handle_adjust_equip_state(const void *input, uint32 input_size);
    void handle_set_multiple_item_pos(const void *input, uint32 input_size);

    void callback_client_welcome();
    void callback_server_welcome();
    void callback_items_received(CSteamID steam_id, const std::vector<Econ_Item> &items);
    void callback_items_removed(CSteamID steam_id);
    void callback_item_updated(CSteamID steam_id, const Econ_Item &item);
    void callback_item_deleted(CSteamID steam_id, uint64 item_id);
    void callback_respawn_request(CSteamID steam_id, double delay = 0.1);

    void network_callback_inventory_request(Common_Message *msg);
    void network_callback_inventory_response(Common_Message *msg);
    void network_callback_item_update(Common_Message *msg);
    void network_callback_item_deletion(Common_Message *msg);
    void network_callback_respawn_request(Common_Message *msg);
    void network_callback(Common_Message *msg);
    void RunCallbacks();

    static void steam_network_callback(void *object, Common_Message *msg);
    static void steam_run_every_runcb(void *object);

public:
    Steam_Game_Coordinator(class Settings *settings, class Networking *network, class Local_Storage *local_storage, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb, bool is_server);
    ~Steam_Game_Coordinator();

    void initialize_gc();
    void shutdown_gc();
    void on_app_id_updated();
    void on_gc_interface_requested();
    void post_message_available_callback(uint32 message_size);

    bool is_server_gc() const noexcept { return is_server; }
    bool is_gc_initialized() const noexcept { return gc_initialized; }
    bool has_welcome_received() const noexcept { return welcome_received; }

    gbe::dota::DotaGcCoordinator *dota_coordinator() noexcept { return dota_gc_.get(); }
    const gbe::dota::DotaGcCoordinator *dota_coordinator() const noexcept { return dota_gc_.get(); }

    void request_wearable_respawn(CSteamID steam_id, double delay = 0.1) { callback_respawn_request(steam_id, delay); }
    void notify_item_updated(CSteamID steam_id, const Econ_Item &item) { callback_item_updated(steam_id, item); }
    std::string build_gc_protomsg_header(uint32 msg_type) { return build_protomsg_header(msg_type); }

    const std::vector<Econ_Item> &get_items() const { return items; }
    std::vector<Econ_Item> &mutable_items() { return items; }
    const std::map<CSteamID, std::vector<Econ_Item>> &get_all_user_items() const { return all_user_items; }
    bool has_items_for_user(CSteamID steam_id) const { return (all_user_items.count(steam_id) != 0); }
    const std::vector<Econ_Item> &get_items_for_user(CSteamID steam_id) const { return all_user_items.at(steam_id); }
    void set_items_for_user(CSteamID steam_id, std::vector<Econ_Item> user_items) {
        all_user_items[steam_id] = std::move(user_items);
    }

    // Public accessor for cross-GC item serialization
    std::string serialize_item_to_gcprotobuf(const Econ_Item &item, CSteamID steam_id) { return item_to_gcprotobuf(item, steam_id); }

    // Public queue management hooks for modular per-game GC coordinators
    void push_incoming_message(uint32 msg_type, const std::string &message) { push_incoming_now(msg_type, message); }
    void push_incoming_immediate(uint32 msg_type, const std::string &message, std::function<void()> on_ready = {},
                                 std::function<void()> on_retrieved = {}) {
        push_incoming_now(msg_type, message, std::move(on_ready), std::move(on_retrieved));
    }
    void push_incoming_delayed(uint32 msg_type, const std::string &message, double delay = 0.1, std::function<void()> on_ready = {}) {
        push_incoming(msg_type, message, delay, std::move(on_ready));
    }
    void clear_message_queues();
    std::pair<size_t, size_t> discard_queued_messages_if(const std::function<bool(uint32 masked_emsg)> &pred);
    bool has_queued_incoming_emsg(uint32 masked_emsg) const;
    bool peek_front_incoming_message(uint32 *out_masked_emsg, uint32 *out_size) const;
    std::pair<size_t, size_t> message_queue_counts() const noexcept { return {pending_messages.size(), incoming_messages.size()}; }

    const std::vector<Econ_Item> &load_items_from_file();
    void save_items_to_file();
    const Econ_Item *set_item_pos(uint64 item_id, uint32 inv_pos, bool is_gc, bool save = true);
    bool delete_item(uint64 item_id, bool is_gc);

    void request_user_items(CSteamID steam_id, SteamAPICall_t api_call, bool is_gc);
    SteamAPICall_t find_items_request(CSteamID steam_id);
    void remove_user_items(CSteamID steam_id);

    void on_client_connected(CSteamID steam_id);
    void on_client_disconnected(CSteamID steam_id);

    // sends a message to the Game Coordinator
    EGCResults SendMessage_( uint32 unMsgType, const void *pubData, uint32 cubData );

    // returns true if there is a message waiting from the game coordinator
    bool IsMessageAvailable( uint32 *pcubMsgSize );

    // fills the provided buffer with the first message in the queue and returns k_EGCResultOK or 
    // returns k_EGCResultNoMessage if there is no message waiting.
    EGCResults RetrieveMessage( uint32 *punMsgType, void *pubDest, uint32 cubDest, uint32 *pcubMsgSize );

};

#endif // __INCLUDED_STEAM_GAME_COORDINATOR_H__
