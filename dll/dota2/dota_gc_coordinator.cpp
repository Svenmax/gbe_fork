/* Dota 2 Standalone Game Coordinator Lifecycle, Event Hooks & Instance Cursor Sync */

#include "dota2/dota_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "dll/lan_ip_filter.h"
#include "dll/dll.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>

uint32 GBE_GetLocalIPv4ForRemoteAddress(uint32 remote_host_order_ip);
std::vector<uint32> GBE_GetLocalIPv4CandidatesForPeer(Networking *network, uint64 peer_steam_id);

namespace gbe {
namespace dota {

DotaGcCoordinator::DotaGcCoordinator(
    Steam_Game_Coordinator &host,
    Settings *settings,
    Networking *network,
    SteamCallBacks *callbacks,
    bool is_server)
    : host_(host),
      settings_(settings),
      network_(network),
      callbacks_(callbacks),
      is_server_(is_server) {
    const DotaLobbyState lobby = CurrentLobby();
    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "coordinator init host=%p is_server=%u shared_lobby=%p valid=%u active=%u lobby_id=%llu match_id=%llu state=%u game_state=%u rev=%llu",
        static_cast<void *>(&host_),
        is_server_ ? 1u : 0u,
        static_cast<const void *>(&GetDotaSessionHub().shared_lobby()),
        lobby.valid ? 1u : 0u,
        lobby.active ? 1u : 0u,
        static_cast<unsigned long long>(lobby.lobby_id),
        static_cast<unsigned long long>(lobby.match_id),
        lobby.state,
        lobby.game_state,
        static_cast<unsigned long long>(GetDotaSessionHub().lobby_revision()));
}

DotaGcCoordinator *DotaGcCoordinator::PeerCoordinator() const noexcept {
    Steam_Client *sc = get_steam_client();
    if (!sc)
        return nullptr;
    Steam_Game_Coordinator *peer_gc = is_server_ ? sc->steam_game_coordinator : sc->steam_gameserver_game_coordinator;
    if (!peer_gc || peer_gc == &host_)
        return nullptr;
    return peer_gc->dota_coordinator();
}

uint32 DotaGcCoordinator::LocalAppId() const noexcept {
    return settings_ ? settings_->get_local_game_id().AppID() : GBE_kDotaAppId;
}

CSteamID DotaGcCoordinator::LocalSteamId() const noexcept {
    return settings_ ? settings_->get_local_steam_id() : k_steamIDNil;
}

uint64 DotaGcCoordinator::LocalSteamId64() const noexcept {
    return LocalSteamId().ConvertToUint64();
}

uint32 DotaGcCoordinator::LocalAccountId() const noexcept {
    return LocalSteamId().GetAccountID();
}

std::string DotaGcCoordinator::LocalPlayerName() const {
    return settings_ ? std::string(settings_->get_local_name()) : std::string("Player");
}

gc::GcDeliveryContext DotaGcCoordinator::DirectDelivery() const {
    return gc::GcDeliveryContext::Direct(LocalAppId(), LocalSteamId64());
}

uint32 DotaGcCoordinator::ResolvePreferredLanServerIp(uint32 explicit_private_ip, uint32 explicit_public_ip) const {
    auto &hub = GetDotaSessionHub();
    if (!::gbe::net::IsPoisonLanAnnounceIPv4(explicit_private_ip)) {
        hub.RecordServerPrivateIp(explicit_private_ip);
    }

    uint32 server_private_ip = explicit_private_ip;
    if (::gbe::net::IsPoisonLanAnnounceIPv4(server_private_ip))
        server_private_ip = hub.known_server_private_ip();
    if (::gbe::net::IsPoisonLanAnnounceIPv4(server_private_ip) && network_)
        server_private_ip = Networking::getPrimaryLocalIPv4();

    const uint32 net_own_ip = network_ ? network_->getOwnIP() : 0u;
    const uint32 effective_own_ip = !::gbe::net::IsPoisonLanAnnounceIPv4(net_own_ip)
        ? net_own_ip
        : (explicit_public_ip != 0u ? explicit_public_ip : net_own_ip);
    const std::vector<uint32> peer_ips = network_ ? network_->getPeerVerifiedOwnIPs() : std::vector<uint32>{};

    std::vector<uint32> lobby_member_local_ips;
    if (network_) {
        const DotaLobbyState lobby = CurrentLobby();
        const uint64 local_sid = LocalSteamId64();
        for (const auto &member : lobby.members) {
            if (member.steam_id == 0ull || member.steam_id == local_sid || member.steam_id == lobby.owner_steam_id)
                continue;
            const std::vector<uint32> member_candidates = GBE_GetLocalIPv4CandidatesForPeer(network_, member.steam_id);
            for (uint32 ip : member_candidates) {
                if (std::find(lobby_member_local_ips.begin(), lobby_member_local_ips.end(), ip) ==
                    lobby_member_local_ips.end()) {
                    lobby_member_local_ips.push_back(ip);
                }
            }
        }
        const uint32 proven_peer_server_ip = hub.verified_peer_server_ip();
        if (!::gbe::net::IsPoisonLanAnnounceIPv4(proven_peer_server_ip)) {
            const uint32 routed_ip = GBE_GetLocalIPv4ForRemoteAddress(proven_peer_server_ip);
            if (!::gbe::net::IsPoisonLanAnnounceIPv4(routed_ip) &&
                std::find(lobby_member_local_ips.begin(), lobby_member_local_ips.end(), routed_ip) ==
                    lobby_member_local_ips.end()) {
                lobby_member_local_ips.push_back(routed_ip);
            }
        }
    }

    const uint32 selected_ip = SelectPreferredDotaLanServerIp(
        hub.verified_remote_connect_ip(),
        server_private_ip,
        effective_own_ip,
        peer_ips,
        lobby_member_local_ips);

    GBE_GC_DebugLog(
        "GC_DOTA_SYNC",
        "resolved LAN server IP=%s (verified_local=%s private=%s own=%s peer_verified_count=%zu member_route_count=%zu)",
        GBE_FormatIPv4(selected_ip).c_str(),
        GBE_FormatIPv4(hub.verified_remote_connect_ip()).c_str(),
        GBE_FormatIPv4(server_private_ip).c_str(),
        GBE_FormatIPv4(effective_own_ip).c_str(),
        peer_ips.size(),
        lobby_member_local_ips.size());

    return selected_ip;
}

bool DotaGcCoordinator::IsLocalParticipant(const DotaLobbyState &lobby) const noexcept {
    if (is_server_)
        return true;
    const uint64 local_sid = LocalSteamId64();
    if (local_sid == 0 || local_sid == lobby.owner_steam_id)
        return true;
    for (const auto &m : lobby.members) {
        if (m.steam_id == local_sid)
            return true;
    }
    return false;
}

void DotaGcCoordinator::UpdateGenericLobbyTrackingFlags(uint64 generic_lobby_id) noexcept {
    if (tracked_generic_lobby_id_ != generic_lobby_id) {
        tracked_generic_lobby_id_ = generic_lobby_id;
        seen_local_in_generic_lobby_ = false;
        kicked_suppressed_logged_ = false;
        waiting_join_confirmation_logged_ = false;
        owner_adoption_suppressed_logged_ = false;
    }
}

void DotaGcCoordinator::SyncInstanceCursors(const char *reason, bool force) {
    const uint64 current_rev = GetDotaSessionHub().lobby_revision();
    if (!force && synced_lobby_revision_ != 0 && synced_lobby_revision_ == current_rev)
        return;

    const DotaLobbyState lobby = CurrentLobby();
    UpdateGenericLobbyTrackingFlags(lobby.generic_lobby_id);

    if (!lobby.valid) {
        synced_lobby_revision_ = current_rev;
        return;
    }

    if (ShouldSuppressAbandonedLobby(lobby.lobby_id))
        return;

    if (!is_server_) {
        if (!lobby.active || !IsLocalParticipant(lobby))
            return;

        synced_lobby_revision_ = current_rev;
        SyncSettingsLobbyFromGenericLobby(lobby, reason ? reason : "sync_client_cursors");
        ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "sync_client_cursors");
        MaybeReplayCurrentPrivateLobbySnapshot(reason ? reason : "sync_client_cursors");
        PushLoginSyncMessages();
        return;
    }

    synced_lobby_revision_ = current_rev;
    SyncSettingsLobbyFromGenericLobby(lobby, reason ? reason : "sync_server_cursors");
    ReapplyPracticeLobbyLaunchRichPresence(reason ? reason : "sync_server_cursors");
}

bool DotaGcCoordinator::SendGcPacket(
    const gc::GcDeliveryContext &delivery,
    uint32 inner_emsg,
    const std::string &inner_payload,
    bool apply_lobby_state,
    uint32 lobby_state,
    uint32 lobby_game_state) {
    uint32 wire_msg_type = 0;
    std::string wire_payload;
    if (!gc::WrapOutboundGcPayload(delivery, inner_emsg, inner_payload, wire_msg_type, wire_payload)) {
        GBE_GC_DebugLog("GC_DOTA_WIRE", "failed wrapping outbound emsg=%u wrapped=%d", inner_emsg, delivery.wrapped ? 1 : 0);
        return false;
    }
    host_.push_incoming_immediate(wire_msg_type, wire_payload, apply_lobby_state, lobby_state, lobby_game_state);
    return true;
}

void DotaGcCoordinator::OnInitialize() {
    SyncInstanceCursors("initialize_gc", /*force=*/true);
    MaybeReplayCurrentPrivateLobbySnapshot("initialize_gc");
}

void DotaGcCoordinator::OnShutdown() {
    synced_lobby_revision_ = 0;
    login_sync_sent_ = false;
    host_showcase_equip_pushed_ = false;
    private_lobby_snapshot_replayed_ = false;
    last_launch_state_pushed_game_state_ = 0;
    last_lobby_poll_time_ = {};
}

bool DotaGcCoordinator::HasActiveServerLobby(uint64 lobby_id) const {
    if (!is_server_ || lobby_id == 0)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id != lobby_id || lobby.owner_steam_id == 0)
        return false;

    Steam_Client *sc = get_steam_client();
    Steam_Game_Coordinator *client_gc = sc ? sc->steam_game_coordinator : nullptr;
    if (client_gc) {
        const DotaGcCoordinator *client_dota = client_gc->dota_coordinator();
        const uint64 host_client_sid = client_dota ? client_dota->LocalSteamId64() : 0ull;
        if (host_client_sid != 0)
            return lobby.owner_steam_id == host_client_sid;
    }

    const uint64 local_sid = LocalSteamId64();
    return local_sid != 0 && lobby.owner_steam_id == local_sid;
}

bool DotaGcCoordinator::OnItemsReceived(CSteamID steam_id, const std::vector<Econ_Item> &items) {
    if (!is_server_)
        return false;

    SyncInstanceCursors("callback_items_received");
    const DotaLobbyState lobby = CurrentLobby();

    if (lobby.active &&
        lobby.lobby_id != 0 &&
        steam_id.BIndividualAccount() &&
        steam_id.ConvertToUint64() == GetLobbyOwnerSteamId()) {
        if (GBE_PushDotaPlayerEquippedItemsCacheToGC(&host_, steam_id, items, false, "callback_items_received_owner_skip_server")) {
            size_t equipped_count = 0;
            for (const Econ_Item &item : items) {
                if (!item.equip_states.empty())
                    ++equipped_count;
            }
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "pushed owner equipped-only CacheSubscribed for server (skipped full generic): steam_id=%llu lobby_id=%llu state=%u game_state=%u equipped=%zu total=%zu",
                static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                static_cast<unsigned long long>(lobby.lobby_id),
                lobby.state,
                lobby.game_state,
                equipped_count,
                items.size());
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "skipping generic CacheSubscribed for active dota owner (no equipped items): steam_id=%llu lobby_id=%llu state=%u game_state=%u items=%zu",
                static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                static_cast<unsigned long long>(lobby.lobby_id),
                lobby.state,
                lobby.game_state,
                items.size());
        }
        return true;
    }

    Steam_Client *steam_client = get_steam_client();
    Steam_Game_Coordinator *client_gc = steam_client ? steam_client->steam_game_coordinator : nullptr;
    if (client_gc) {
        const DotaGcCoordinator *client_dota = client_gc->dota_coordinator();
        const uint64 host_sid = client_dota ? client_dota->LocalSteamId64() : 0ull;
        const bool is_host_by_id = (host_sid != 0ull && steam_id.ConvertToUint64() == host_sid);
        const bool is_host_by_inventory = (!items.empty() && items.size() == client_gc->get_items().size());
        if (is_host_by_id || is_host_by_inventory) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "skipping generic CacheSubscribed for host (fallback): steam_id=%llu lobby_active=%d lobby_id=%llu items=%zu match_by_id=%d match_by_inv=%d",
                static_cast<unsigned long long>(steam_id.ConvertToUint64()),
                lobby.active ? 1 : 0,
                static_cast<unsigned long long>(lobby.lobby_id),
                items.size(),
                is_host_by_id ? 1 : 0,
                is_host_by_inventory ? 1 : 0);
            return true;
        }
    }

    return false;
}

bool DotaGcCoordinator::ShouldSuppressItemsRemoved(CSteamID steam_id) const {
    const DotaLobbyState lobby = CurrentLobby();
    if (lobby.active &&
        lobby.lobby_id != 0 &&
        lobby.state < 3u &&
        steam_id.BIndividualAccount() &&
        steam_id.ConvertToUint64() == GetLobbyOwnerSteamId()) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "skipping generic CacheUnsubscribed for active dota owner steam_id=%llu lobby_id=%llu state=%u game_state=%u launch_phase=%s is_server=%u",
            static_cast<unsigned long long>(steam_id.ConvertToUint64()),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            GBE_DescribeDotaLaunchPhase(lobby.launch_phase),
            is_server_ ? 1u : 0u);
        return true;
    }
    return false;
}

void DotaGcCoordinator::OnInventoryResponseReceived(uint64 user_steamid, const std::vector<Econ_Item> &items) {
    if (!is_server_)
        return;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return;

    std::vector<const Econ_Item *> equipped_items;
    for (const Econ_Item &item : items) {
        if (!item.equip_states.empty())
            equipped_items.push_back(&item);
    }

    if (!equipped_items.empty()) {
        const CSteamID player_steam_id(user_steamid);
        const bool is_owner = (user_steamid == GetLobbyOwnerSteamId());

        GBE_PushDotaPlayerEquippedItemsCacheToGC(
            &host_,
            player_steam_id,
            items,
            true,
            is_owner ? "inventory_response_owner_resubscribe_server" : "inventory_response_remote_resubscribe");
        host_.request_wearable_respawn(player_steam_id, 0.1);
        host_.request_wearable_respawn(player_steam_id, 1.5);

        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "pushed %s player item CacheSubscribed for server after inventory response: steam64=%llu equipped_items=%zu total_items=%zu unsub_first=1",
            is_owner ? "owner" : "remote",
            static_cast<unsigned long long>(user_steamid),
            equipped_items.size(),
            items.size());
    }
}

bool DotaGcCoordinator::OnClientConnected(CSteamID steam_id, bool gc_initialized) {
    if (!is_server_ || !gc_initialized)
        return true;

    SyncInstanceCursors("on_client_connected");
    const DotaLobbyState lobby = CurrentLobby();
    const uint64 connected_steam_id = steam_id.ConvertToUint64();
    const uint64 owner_steam_id = GetLobbyOwnerSteamId();

    if (lobby.active && lobby.lobby_id != 0 && connected_steam_id != 0 && connected_steam_id == owner_steam_id) {
        if (ShouldSuppressAbandonedLobby(lobby.lobby_id)) {
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "ignoring owner reconnect for suppressed abandoned lobby steam_id=%llu lobby_id=%llu state=%u game_state=%u",
                static_cast<unsigned long long>(connected_steam_id),
                static_cast<unsigned long long>(lobby.lobby_id),
                lobby.state,
                lobby.game_state);
            return false;
        }
        if (!lobby.owner_connected) {
            MutateAuthoritativeLobby("owner_connected", [](DotaLobbyState &s) {
                s.owner_connected = true;
            });
        }
    } else if (lobby.active && lobby.lobby_id != 0 && connected_steam_id != 0) {
        if (SetLobbyMemberConnected(connected_steam_id, true, "member_connected")) {
            const DotaLobbyState updated = CurrentLobby();
            GBE_GC_DebugLog(
                "GC_DOTA_SYNC",
                "marked Dota lobby member connected steam_id=%llu lobby_id=%llu state=%u game_state=%u members=%zu",
                static_cast<unsigned long long>(connected_steam_id),
                static_cast<unsigned long long>(updated.lobby_id),
                updated.state,
                updated.game_state,
                updated.members.size());
        }
    }

    return true;
}

bool DotaGcCoordinator::OnClientDisconnected(CSteamID steam_id) {
    if (!is_server_)
        return false;

    const DotaLobbyState lobby = CurrentLobby();
    if (!lobby.active || lobby.lobby_id == 0)
        return false;

    const uint64 disconnected_steam_id = steam_id.ConvertToUint64();
    if (disconnected_steam_id == 0)
        return false;

    const uint64 owner_steam_id = GetLobbyOwnerSteamId();
    const bool postgame_suppress_publish = lobby.state >= 3u;

    if (disconnected_steam_id == owner_steam_id) {
        MutateAuthoritativeLobby(
            "owner_disconnected",
            [](DotaLobbyState &s) { s.owner_connected = false; },
            /*allow_client_override=*/false,
            /*publish_server_lan_kv=*/!postgame_suppress_publish);

        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "preserving owner inventory cache across dota reconnect steam_id=%llu lobby_id=%llu state=%u game_state=%u launch_phase=%s abandon_postgame=%u postgame_suppress=%u",
            static_cast<unsigned long long>(disconnected_steam_id),
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            GBE_DescribeDotaLaunchPhase(lobby.launch_phase),
            lobby.abandon_postgame_active ? 1u : 0u,
            postgame_suppress_publish ? 1u : 0u);
        return true;
    }

    bool member_changed = false;
    const DotaLobbyState updated = MutateAuthoritativeLobby(
        "member_disconnected",
        [&](DotaLobbyState &s) {
            for (auto &member : s.members) {
                if (member.steam_id == disconnected_steam_id && member.connected) {
                    member.connected = false;
                    member_changed = true;
                    break;
                }
            }
        },
        /*allow_client_override=*/false,
        /*publish_server_lan_kv=*/!postgame_suppress_publish);

    if (member_changed) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "marked Dota lobby member disconnected steam_id=%llu lobby_id=%llu state=%u game_state=%u members=%zu postgame_suppress=%u",
            static_cast<unsigned long long>(disconnected_steam_id),
            static_cast<unsigned long long>(updated.lobby_id),
            updated.state,
            updated.game_state,
            updated.members.size(),
            postgame_suppress_publish ? 1u : 0u);
    }

    return false;
}

bool DotaGcCoordinator::HandleFriendMessage(Common_Message *msg) {
    return HandleFriendLobbyInviteMessage(msg);
}

bool DotaGcCoordinator::HandleSteamMessage(Common_Message *msg) {
    if (HandleNetworkLobbyInviteMessage(msg))
        return true;
    return HandleNetworkChatMessage(msg);
}

void DotaGcCoordinator::OnPeerLowLevelDisconnect() {
    Steam_Client *steam_client = get_steam_client();
    if (steam_client && steam_client->steam_matchmaking)
        steam_client->steam_matchmaking->RefreshLobbyCallbacksForDota();
    if (MaybeHandlePracticeLobbyKicked("network_low_level_disconnect"))
        return;
    MaybeNotifyPracticeLobbyMembersChanged("network_low_level_disconnect");
}

void DotaGcCoordinator::OnMessageRetrieved(uint32 msg_type, const std::string &msg_body) {
    const uint32 masked_emsg = GBE_GC_MaskedEMsg(msg_type);
    const DotaLobbyState lobby = CurrentLobby();

    if (pending_abandon_finalize_after_7014_ &&
        masked_emsg == GBE_kDotaOtherLeftChannel &&
        GBE_IsDotaOtherLeftChannelPayloadForChannel(msg_body, lobby.abandon_pre_postgame_chat_channel_id)) {
        const uint64 finalize_lobby_id = pending_abandon_finalize_lobby_id_;
        pending_abandon_finalize_after_7014_ = false;
        pending_abandon_finalize_lobby_id_ = 0;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed pending 7014; finalizing abandon teardown LobbyID=%llu channel=%llu",
            static_cast<unsigned long long>(finalize_lobby_id),
            static_cast<unsigned long long>(lobby.abandon_pre_postgame_chat_channel_id));
        FinalizeAbandonAfterOtherLeftChannel(finalize_lobby_id, "7014_pre_postgame_retrieved");
    }

    if (GetDotaSessionHub().IsNormalSignoutPendingAfter25() &&
        masked_emsg == GBE_kDotaCacheUnsubscribed) {
        uint64 finalize_lobby_id = 0;
        (void)GetDotaSessionHub().ConsumeNormalSignoutAfter25(
            &finalize_lobby_id, "7004_signout_after_25_retrieved", is_server_, static_cast<const void *>(&host_));
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed normal signout 25; finalizing postgame teardown LobbyID=%llu",
            static_cast<unsigned long long>(finalize_lobby_id));
        FinalizeNormalSignoutAfterCacheUnsubscribed(finalize_lobby_id, "7004_signout_after_25_retrieved");
    }

    if (pending_reset_after_cache_unsubscribed_ &&
        masked_emsg == GBE_kDotaCacheUnsubscribed) {
        const uint64 pending_lobby_id = pending_reset_after_cache_unsubscribed_lobby_id_;
        pending_reset_after_cache_unsubscribed_ = false;
        pending_reset_after_cache_unsubscribed_lobby_id_ = 0;
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Consumed pending 25; applying deferred current-game reset for LobbyID=%llu",
            static_cast<unsigned long long>(pending_lobby_id));
        ResetGcMemory("7035_disconnect_current_game_after_25", true, true);
    }
}

void DotaGcCoordinator::OnRunCallbacks() {
    const DotaLobbyState lobby = CurrentLobby();

    {
        bool skip_lobby_poll = false;
        if (!is_server_ && lobby.active && lobby.lan && lobby.state == 2u && lobby.match_id != 0ull) {
            if (!check_timedout(last_lobby_poll_time_, 0.5))
                skip_lobby_poll = true;
            else
                last_lobby_poll_time_ = std::chrono::high_resolution_clock::now();
        }
        if (!skip_lobby_poll) {
            if (!MaybeHandlePracticeLobbyKicked("run_callbacks_generic_lobby_members_changed"))
                MaybeNotifyPracticeLobbyMembersChanged("run_callbacks_generic_lobby_members_changed");
        }
    }

    if (!is_server_ && lobby.active && lobby.server_id != 0 && lobby.state >= 1u && network_) {
        if (GetDotaSessionHub().TryMarkMatchEquippedBroadcastSent(lobby.match_id)) {
            std::vector<const Econ_Item *> equipped_items;
            for (const auto &item : host_.get_items()) {
                if (!item.equip_states.empty())
                    equipped_items.push_back(&item);
            }

            if (!equipped_items.empty()) {
                auto response_msg = new GameServer_Items_Messages::InventoryResponse();
                response_msg->set_steam_api_call(0);

                for (const Econ_Item *ep : equipped_items) {
                    auto new_item = response_msg->add_items();
                    new_item->set_id(ep->id);
                    new_item->set_def(ep->def);
                    new_item->set_level(ep->level);
                    new_item->set_quality(static_cast<int32>(ep->quality));
                    new_item->set_inv_pos(ep->inv_pos);
                    new_item->set_quantity(ep->quantity);
                    new_item->set_flags(ep->flags);
                    new_item->set_origin(ep->origin);
                    new_item->set_original_id(ep->original_id);
                    new_item->set_in_use(ep->in_use);
                    new_item->set_style(ep->style);

                    for (const auto &[class_id, slot_id] : ep->equip_states) {
                        auto new_state = new_item->add_equip_states();
                        new_state->set_class_id(class_id);
                        new_state->set_slot_id(slot_id);
                    }

                    for (const Econ_Item_Attribute &attr : ep->attributes) {
                        auto new_attr = new_item->add_attributes();
                        new_attr->set_def(attr.def);
                        new_attr->set_value(attr.value);
                        new_attr->set_value_bytes(attr.value_bytes);
                    }
                }

                auto gameserver_items_msg = new GameServer_Items_Messages();
                gameserver_items_msg->set_type(GameServer_Items_Messages::Response_Inventory);
                gameserver_items_msg->set_is_gc(true);
                gameserver_items_msg->set_allocated_inventory_response(response_msg);

                Common_Message msg{};
                msg.set_allocated_gameserver_items_messages(gameserver_items_msg);
                msg.set_source_id(LocalSteamId64());
                network_->sendToAllGameservers(&msg, true);

                GBE_GC_DebugLog(
                    "GC_DOTA_DIRECT",
                    "broadcast initial equipped items to gameservers: steam64=%llu equipped_items=%zu match_id=%llu",
                    static_cast<unsigned long long>(LocalSteamId64()),
                    equipped_items.size(),
                    static_cast<unsigned long long>(lobby.match_id));
            }
        }
    }
}

} // namespace dota
} // namespace gbe
