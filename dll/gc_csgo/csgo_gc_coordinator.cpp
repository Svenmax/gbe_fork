// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_session.h"
#include "csgo_random.h"
#include "dll/steam_game_coordinator.h"
#include "gc_common/gc_message_router.h"

namespace gbe::csgo {

CsgoGcCoordinator::CsgoGcCoordinator(Steam_Game_Coordinator &host, Settings &settings, Networking &network,
                                     Local_Storage &storage)
    : impl_(std::make_unique<Impl>(host, settings, network, storage)) {
}
CsgoGcCoordinator::~CsgoGcCoordinator() = default;

CsgoGcCoordinator::Impl::Impl(Steam_Game_Coordinator &host, Settings &settings, Networking &network,
                              Local_Storage &storage)
    : host(host), network(network), app(settings.get_local_game_id().AppID()),
      id(settings.get_local_steam_id().ConvertToUint64()), server(host.is_server_gc()),
      disableNetworking(settings.disable_networking),
      config(fs::u8path(Local_Storage::get_game_settings_path()) / "csgo"),
      delivery(gc::GcDeliveryContext::Direct(app, id)) {
    if (!server) {
        fs::path path;
        const std::string storageDir = storage.get_path(Local_Storage::inventory_storage_folder);
        if (!storageDir.empty())
            path = fs::u8path(storageDir) / ("csgo_" + std::to_string(id) + ".txt");
        inventory = std::make_unique<Inventory>(id, config, path);
        std::error_code ec;
        const bool hasSave = !path.empty() && fs::exists(path, ec) && !ec;
        if (!hasSave && !ec && !fs::exists(config.m_initialInventory, ec) && !ec)
            inventory->ImportLegacy(host.load_items_from_file(), settings.use_32bit_inventory_item_ids);
        inventory->GenerateCosmetics();
    }
}

void CsgoGcCoordinator::Impl::Send(uint32_t type, const google::protobuf::MessageLite &message,
                                   const Packet *request) {
    uint32_t wireType{};
    std::string payload;
    if (gc::BuildOutboundGcReply(request ? request->delivery : delivery, type, request && request->has_source_job,
                                 request ? request->source_job_id : 0, message.SerializeAsString(), wireType,
                                 payload))
        host.push_incoming_immediate(wireType, payload);
}

CMsgGCCStrike15_v2_MatchmakingGC2ClientHello CsgoGcCoordinator::Impl::MatchmakingHello() const {
    CMsgGCCStrike15_v2_MatchmakingGC2ClientHello hello;
    hello.set_account_id(AccountId());
    hello.set_vac_banned(config.m_vacBanned);
    hello.set_player_level(config.m_level);
    hello.set_player_cur_xp(config.m_xp);
    auto *stats = hello.mutable_global_stats();
    stats->set_players_online(0);
    stats->set_servers_online(0);
    stats->set_players_searching(0);
    stats->set_servers_available(0);
    stats->set_ongoing_matches(0);
    stats->set_search_time_avg(0);
    auto *rank = hello.mutable_ranking();
    rank->set_account_id(AccountId());
    rank->set_rank_id(config.m_competitiveRank);
    rank->set_wins(config.m_competitiveWins);
    auto *commend = hello.mutable_commendation();
    commend->set_cmd_friendly(config.m_commendedFriendly);
    commend->set_cmd_teaching(config.m_commendedTeaching);
    commend->set_cmd_leader(config.m_commendedLeader);
    return hello;
}

void CsgoGcCoordinator::Impl::SendServerWelcome(const Packet *request) {
    // Some servers connect players before Hello, so the first subscriptions
    // may already have been sent using the default direct envelope.
    const bool changed = request && (delivery.wrapped != request->delivery.wrapped ||
                                     delivery.outer_session_field_raw != request->delivery.outer_session_field_raw);
    const bool pending = serverWelcome == ServerWelcome::Provisional &&
                         host.has_queued_incoming_emsg(k_EMsgGCServerWelcome);
    if (pending && request && !changed && !request->has_source_job) {
        serverWelcome = ServerWelcome::Confirmed;
        return;
    }
    const bool replacePending = request && serverWelcome == ServerWelcome::Provisional && (changed || pending);
    if (replacePending) {
        // Replace the provisional stream, including item acknowledgements
        // that would otherwise precede the welcome in the wrong envelope.
        host.discard_queued_messages_if([](uint32_t type) {
            return type == k_EMsgGCServerWelcome || type == k_ESOMsg_CacheSubscribed ||
                   type == k_ESOMsg_CacheUnsubscribed || type == k_ESOMsg_Create ||
                   type == k_ESOMsg_Destroy || type == k_ESOMsg_UpdateMultiple ||
                   type == k_EMsgGCItemAcknowledged;
        });
    }
    if (request)
        delivery = request->delivery;
    serverWelcome = request ? ServerWelcome::Confirmed : ServerWelcome::Provisional;

    CMsgCStrike15Welcome game;
    game.set_gscookieid(GameServerCookieId);
    CMsgClientWelcome welcome;
    welcome.set_version(0);
    welcome.set_rtime32_gc_welcome_timestamp(static_cast<uint32_t>(std::time(nullptr)));
    welcome.set_game_data(game.SerializeAsString());
    Send(k_EMsgGCServerWelcome, welcome, request);
    if (changed || replacePending) {
        for (const auto &entry : players)
            if (entry.second.cache.has_version())
                Send(k_ESOMsg_CacheSubscribed, entry.second.cache);
    }
}

bool CsgoGcCoordinator::Impl::Hello(const Packet &request) {
    if (server != (request.inner_emsg == k_EMsgGCServerHello))
        return false;
    if (server ? !CMsgServerHello{}.ParseFromString(request.body)
               : !CMsgClientHello{}.ParseFromString(request.body))
        return false;
    if (server) {
        SendServerWelcome(&request);
        return true;
    }
    delivery = request.delivery;
    CMsgCStrike15Welcome game;
    CMsgClientWelcome welcome;
    welcome.set_version(0);
    welcome.set_rtime32_gc_welcome_timestamp(static_cast<uint32_t>(std::time(nullptr)));

    game.set_store_item_hash(136617352);
    game.set_timeplayedconsecutively(0);
    game.set_last_time_played(welcome.rtime32_gc_welcome_timestamp());
    game.set_last_ip_address(0x7f000001);
    welcome.set_game_data(game.SerializeAsString());
    auto profile = MatchmakingHello();
    welcome.set_game_data2(profile.SerializeAsString());
    welcome.mutable_location()->set_country(config.m_country);
    welcome.set_txn_country_code(config.m_country);
    welcome.set_currency(config.m_currency);
    inventory->BuildCacheSubscription(*welcome.add_outofdate_subscribed_caches(), config.m_level, false);
    Send(k_EMsgGCClientWelcome, welcome, &request);
    Send(k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello, profile);

    CMsgGCCStrike15_v2_ClientGCRankUpdate ranks;
    auto add = [&](uint32_t type, uint32_t rankId, uint32_t wins) {
        auto *rank = ranks.add_rankings();
        rank->set_account_id(AccountId());
        rank->set_rank_type_id(type);
        rank->set_rank_id(rankId);
        rank->set_wins(wins);
    };
    add(RankTypeCompetitive, config.m_competitiveRank, config.m_competitiveWins);
    add(RankTypeWingman, config.m_wingmanRank, config.m_wingmanWins);
    add(RankTypeDangerZone, config.m_dangerZoneRank, config.m_dangerZoneWins);
    Send(k_EMsgGCCStrike15_v2_ClientGCRankUpdate, ranks);
    return true;
}

bool CsgoGcCoordinator::Impl::Profile(const Packet &request) {
    if (server)
        return false;
    switch (request.inner_emsg) {
    case k_EMsgGCCStrike15_v2_MatchmakingClient2GCHello:
        if (!CMsgGCCStrike15_v2_MatchmakingClient2GCHello{}.ParseFromString(request.body))
            return false;
        Send(k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello, MatchmakingHello(), &request);
        break;
    case k_EMsgGCCStrike15_v2_Party_Register: {
        CMsgGCCStrike15_v2_Party_Register response;
        if (!response.ParseFromString(request.body))
            return false;
        if (!response.id())
            response.set_id(Random::Uint32(1));
        response.set_apr(1);
        response.set_ark(config.m_competitiveRank * 10);
        response.set_grp(3);
        response.set_slots(5);
        Send(request.inner_emsg, response, &request);
        break;
    }
    case k_EMsgGCCStrike15_v2_ClientRequestJoinServerData: {
        CMsgGCCStrike15_v2_ClientRequestJoinServerData response;
        if (!response.ParseFromString(request.body) || !response.server_port() || response.server_port() > 65535)
            return false;
        const auto ip = response.server_ip();
        auto *res = response.mutable_res();
        res->Clear();
        res->set_serverid(response.serverid() ? response.serverid() : response.version());
        res->set_direct_udp_ip(ip);
        res->set_direct_udp_port(response.server_port());
        res->set_reservationid(GameServerCookieId);
        char address[32];
        std::snprintf(address, sizeof(address), "%u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255,
                      ip & 255, response.server_port());
        res->set_server_address(address);
        Send(request.inner_emsg, response, &request);
        break;
    }
    case k_EMsgGCCStrike15_v2_GetEventFavorites_Request: {
        CMsgGCCStrike15_v2_GetEventFavorites_Request query;
        if (!query.ParseFromString(request.body))
            return false;
        CMsgGCCStrike15_v2_GetEventFavorites_Response response;
        response.set_all_events(query.all_events());
        response.set_json_favorites("[]");
        response.set_json_featured("[]");
        Send(k_EMsgGCCStrike15_v2_GetEventFavorites_Response, response, &request);
        break;
    }
    default:
        return false;
    }
    return true;
}

void CsgoGcCoordinator::HandleMessage(uint32_t type, const void *data, uint32_t size) {
    if (!data || size > 4 * 1024 * 1024)
        return;
    if (!(type & gc::kProtoMask)) {
        if (!impl_->server)
            impl_->HandleLegacy(type, data, size);
        return;
    }
    Impl::Packet packet;
    uint32_t wireType{};
    if (size < sizeof(wireType))
        return;
    std::memcpy(&wireType, data, sizeof(wireType));
    if (wireType != type)
        return;
    if (gc::MaskEMsg(type) == gc::kEMsgClientToGC) {
        if (!gc::DecodeWrappedClientToGcPacket(impl_->app, impl_->id, data, size, packet) ||
            packet.delivery.app_id != impl_->app)
            return;
    } else if (!gc::DecodeDirectGcPacket(impl_->app, impl_->id, type, data, size, packet)) {
        return;
    }

    static const auto router = [] {
        gc::GcMessageRouter<Impl> routes;
        for (auto msg : {k_EMsgGCClientHello, k_EMsgGCClientHelloPartner, k_EMsgGCClientHelloPW,
                         k_EMsgGCClientHelloR2, k_EMsgGCClientHelloR3, k_EMsgGCClientHelloR4, k_EMsgGCServerHello})
            routes.Register(msg, "CSGO_Hello", &Impl::Hello);
        for (auto msg :
             {k_EMsgGCCStrike15_v2_MatchmakingClient2GCHello, k_EMsgGCCStrike15_v2_Party_Register,
              k_EMsgGCCStrike15_v2_ClientRequestJoinServerData, k_EMsgGCCStrike15_v2_GetEventFavorites_Request})
            routes.Register(msg, "CSGO_Profile", &Impl::Profile);
        for (auto msg :
             {k_EMsgGCRequestInventoryRefresh, k_EMsgGCAdjustItemEquippedState, k_EMsgGCSetItemPositions,
              k_EMsgGCApplySticker, k_EMsgGCUseItemRequest, k_EMsgGCCasketItemAdd, k_EMsgGCCasketItemExtract,
              k_EMsgGCCasketItemLoadContents, k_EMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest,
              k_EMsgGC_IncrementKillCountAttribute})
            routes.Register(msg, "CSGO_Inventory", &Impl::HandleInventory);
        return routes;
    }();
    router.Dispatch(*impl_, packet);
}

} // namespace gbe::csgo
