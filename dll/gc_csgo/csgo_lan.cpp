// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_session.h"
#include "csgo_random.h"
#include "diag/gbe_diag_log.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include <map>

namespace gbe::csgo {
namespace {
using namespace std::chrono_literals;
constexpr size_t MaxSessionBytes = 256 * 1024;
constexpr int MaxEquipped = 256;
using ObjectKey = std::pair<int, uint64_t>;
using Objects = std::map<ObjectKey, std::string>;

// Validate the whole remote cache before queuing any game messages. A player
// cannot submit account data or a loadout belonging to another connection.
bool IndexSnapshot(uint64_t owner, const CMsgSOCacheSubscribed &cache, Objects &objects) {
    if (!cache.version() || cache.owner() != owner || cache.owner_soid().id() != owner ||
        cache.owner_soid().type() != SoIdTypeSteamId || cache.objects_size() != 3)
        return false;
    std::unordered_set<int> types;
    const auto account = static_cast<uint32_t>(owner);
    for (const auto &group : cache.objects()) {
        if (!types.insert(group.type_id()).second || group.object_data_size() > MaxEquipped)
            return false;
        if (group.type_id() == SOTypePersonaDataPublic) {
            if (group.object_data_size() != 1)
                return false;
        } else if (group.type_id() != SOTypeItem &&
                   group.type_id() != SOTypeDefaultEquippedDefinitionInstanceClient)
            return false;
        for (const auto &bytes : group.object_data()) {
            uint64_t key = 0;
            if (group.type_id() == SOTypeItem) {
                CSOEconItem item;
                if (!item.ParseFromString(bytes) || item.account_id() != account || !item.def_index() ||
                    !item.id() || item.id() != ComposeItemId(account, static_cast<uint32_t>(item.id())) ||
                    !item.equipped_state_size() || item.equipped_state_size() > MaxEquipped ||
                    item.has_interior_item())
                    return false;
                key = item.id();
            } else if (group.type_id() == SOTypeDefaultEquippedDefinitionInstanceClient) {
                CSOEconDefaultEquippedDefinitionInstanceClient equip;
                if (!equip.ParseFromString(bytes) || equip.account_id() != account || !equip.item_definition())
                    return false;
                key = (static_cast<uint64_t>(equip.class_id()) << 32) | equip.slot_id();
            } else {
                CSOPersonaDataPublic persona;
                if (!persona.ParseFromString(bytes))
                    return false;
            }
            if (!objects.emplace(ObjectKey{group.type_id(), key}, bytes).second)
                return false;
        }
    }
    return true;
}

template <class T> void SetOwner(T &message, uint64_t id) {
    message.set_owner(id);
    message.mutable_owner_soid()->set_id(id);
    message.mutable_owner_soid()->set_type(SoIdTypeSteamId);
}
} // namespace

bool CsgoGcCoordinator::Impl::SendLan(uint64_t peer, const InventorySession &message) {
    if (message.ByteSizeLong() > MaxSessionBytes)
        return false;
    Common_Message packet;
    packet.set_source_id(id);
    packet.set_dest_id(peer);
    auto *data = packet.mutable_gameserver_items_messages();
    data->set_is_gc(true);
    data->set_type(GameServer_Items_Messages::GC_Session);
    data->set_gc_payload(message.SerializeAsString());
    // GBE disables even loopback sends in offline mode. A local listen server
    // can still exchange the same validated packets without opening sockets.
    if (disableNetworking) {
        auto *client = get_steam_client();
        if (!client)
            return false;
        auto *endpoint = server ? client->steam_game_coordinator : client->steam_gameserver_game_coordinator;
        auto *other = endpoint ? endpoint->csgo_coordinator() : nullptr;
        if (!other || other->impl_->id != peer || other->impl_->app != app)
            return false;
        other->OnNetworkMessage(packet);
        return true;
    }
    return network.sendTo(&packet, true);
}

void CsgoGcCoordinator::OnClientConnected(uint64_t id) {
    if (!impl_->server || !id)
        return;
    auto &peer = impl_->players[id];
    if (!peer.session)
        peer.session = (static_cast<uint64_t>(Random::Uint32()) << 32) | Random::Uint32(1);
    peer.nextRequest = {};
    OnRunCallbacks();
}

void CsgoGcCoordinator::Impl::EndSubscription(uint64_t owner, Peer &peer) {
    if (peer.cache.has_version()) {
        CMsgSOCacheUnsubscribed unsub;
        SetOwner(unsub, owner);
        Send(k_ESOMsg_CacheUnsubscribed, unsub);
    }
    peer = {};
}

void CsgoGcCoordinator::OnClientDisconnected(uint64_t id) {
    auto it = impl_->players.find(id);
    if (it == impl_->players.end())
        return;
    if (it->second.session) {
        InventorySession stop;
        stop.set_kind(InventorySession::DISCONNECT);
        stop.set_session(it->second.session);
        impl_->SendLan(id, stop);
        impl_->EndSubscription(id, it->second);
    }
    impl_->players.erase(it);
}

void CsgoGcCoordinator::OnRunCallbacks() {
    const auto now = Impl::Clock::now();
    if (!impl_->server) {
        if (now >= impl_->leaseUntil)
            impl_->serverId = 0;
        if (impl_->serverId && impl_->snapshotPending && now >= impl_->nextSnapshot)
            impl_->SendSnapshot();
        return;
    }
    for (auto &[id, peer] : impl_->players) {
        if (!peer.session || now < peer.nextRequest)
            continue;
        InventorySession request;
        request.set_kind(InventorySession::REQUEST);
        request.set_session(peer.session);
        impl_->SendLan(id, request);
        // Refresh periodically to recover from a dropped link or client restart.
        peer.nextRequest = now + (peer.cache.has_version() ? 10s : 1s);
    }
}

void CsgoGcCoordinator::Impl::SendSnapshot() {
    InventorySession message;
    message.set_kind(InventorySession::SNAPSHOT);
    message.set_session(session);
    inventory->BuildCacheSubscription(*message.mutable_cache(), config.m_level, true);
    snapshotPending = !SendLan(serverId, message);
    nextSnapshot = Clock::now() + 1s;
}

void CsgoGcCoordinator::Impl::ReceiveSnapshot(uint64_t owner, Peer &peer, const CMsgSOCacheSubscribed &cache) {
    if (cache.version() <= peer.cache.version())
        return;
    Objects before, after;
    if (!IndexSnapshot(owner, cache, after)) {
        GBE_DIAG_WARN("GC_CSGO", "Rejected invalid CS:GO LAN snapshot from %llu (version=%llu, groups=%d)",
                      static_cast<unsigned long long>(owner), static_cast<unsigned long long>(cache.version()),
                      cache.objects_size());
        return;
    }
    if (!peer.cache.has_version()) {
        if (serverWelcome == ServerWelcome::Pending)
            SendServerWelcome(nullptr);
        Send(k_ESOMsg_CacheSubscribed, cache);
    } else {
        if (!IndexSnapshot(owner, peer.cache, before))
            return;
        auto single = [&](uint32_t type, int kind, const std::string &bytes) {
            CMsgSOSingleObject message;
            SetOwner(message, owner);
            message.set_type_id(kind);
            message.set_version(cache.version());
            message.set_object_data(bytes);
            Send(type, message);
        };
        for (const auto &[key, bytes] : before)
            if (!after.count(key))
                single(k_ESOMsg_Destroy, key.first, bytes);

        CMsgSOMultipleObjects changes;
        SetOwner(changes, owner);
        changes.set_version(cache.version());
        for (const auto &[key, bytes] : after) {
            auto previous = before.find(key);
            if (previous == before.end())
                single(k_ESOMsg_Create, key.first, bytes);
            else if (bytes != previous->second) {
                auto *object = changes.add_objects_modified();
                object->set_type_id(key.first);
                object->set_object_data(bytes);
            }
        }
        if (changes.objects_modified_size())
            Send(k_ESOMsg_UpdateMultiple, changes);
    }
    peer.cache = cache;
}

void CsgoGcCoordinator::Impl::ForwardKill(const CMsgIncrementKillCountAttribute &increment) {
    if (increment.event_type() || !increment.amount() || increment.amount() > 1000)
        return;
    for (const auto &[id, peer] : players) {
        if (static_cast<uint32_t>(id) != increment.killer_account_id())
            continue;
        Objects equipped;
        if (!IndexSnapshot(id, peer.cache, equipped) || !equipped.count({SOTypeItem, increment.item_id()}))
            return;
        InventorySession message;
        message.set_kind(InventorySession::KILL_COUNT);
        message.set_session(peer.session);
        *message.mutable_increment() = increment;
        SendLan(id, message);
        return;
    }
}

void CsgoGcCoordinator::Impl::Acknowledge(const CMsgItemAcknowledged &ack) {
    InventorySession message;
    message.set_kind(InventorySession::ACKNOWLEDGE);
    message.set_session(session);
    *message.mutable_acknowledgement() = ack;
    SendLan(serverId, message);
}

void CsgoGcCoordinator::OnNetworkMessage(const Common_Message &message) {
    const auto source = message.source_id();
    auto &state = *impl_;
    if (message.has_low_level()) {
        const auto type = message.low_level().type();
        if (state.server) {
            // A transport reconnect may occur without another game join.
            // Only the game's leave callback removes player membership.
            auto peer = state.players.find(source);
            if (peer == state.players.end())
                return;
            if (type == Low_Level::DISCONNECT)
                state.EndSubscription(source, peer->second);
            else if (type == Low_Level::CONNECT && !peer->second.session)
                OnClientConnected(source);
        } else if (type == Low_Level::DISCONNECT && state.serverId == source) {
            state.serverId = 0;
        }
        return;
    }
    const auto &data = message.gameserver_items_messages();
    if (!source || message.dest_id() != state.id || !data.is_gc() ||
        data.type() != GameServer_Items_Messages::GC_Session || data.gc_payload().size() > MaxSessionBytes)
        return;

    InventorySession packet;
    if (!packet.ParseFromString(data.gc_payload()) || !packet.has_kind() || !packet.session())
        return;
    if (state.server) {
        auto peer = state.players.find(source);
        if (peer == state.players.end() || packet.session() != peer->second.session)
            return;
        if (packet.kind() == InventorySession::SNAPSHOT && packet.has_cache())
            state.ReceiveSnapshot(source, peer->second, packet.cache());
        if (packet.kind() == InventorySession::ACKNOWLEDGE && peer->second.cache.has_version() &&
            packet.has_acknowledgement() && packet.acknowledgement().has_iteminfo() &&
            packet.acknowledgement().iteminfo().accountid() == static_cast<uint32_t>(source))
            state.Send(k_EMsgGCItemAcknowledged, packet.acknowledgement());
        return;
    }

    CSteamID sender;
    sender.SetFromUint64(source);
    if (!sender.BGameServerAccount())
        return;
    if (packet.kind() == InventorySession::REQUEST) {
        if (state.serverId && state.serverId != source && Impl::Clock::now() < state.leaseUntil)
            return;
        state.serverId = source;
        state.session = packet.session();
        state.leaseUntil = Impl::Clock::now() + 30s;
        state.SendSnapshot();
    } else if (state.serverId == source && packet.session() == state.session &&
               Impl::Clock::now() < state.leaseUntil) {
        if (packet.kind() == InventorySession::DISCONNECT)
            state.serverId = 0;
        if (packet.kind() == InventorySession::KILL_COUNT && packet.has_increment()) {
            const auto &inc = packet.increment();
            if (inc.killer_account_id() == state.AccountId() && !inc.event_type() && inc.amount() &&
                inc.amount() <= 1000 && state.inventory->IsEquipped(inc.item_id()))
                state.Publish(state.inventory->IncrementKillCountAttribute(inc.item_id(), inc.amount()));
        }
    }
}
} // namespace gbe::csgo
