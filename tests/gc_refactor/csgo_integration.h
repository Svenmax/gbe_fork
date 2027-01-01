// Included by test_gc_integration.cpp inside its anonymous namespace.
// Exercise the production GC queue, including direct and wrapped envelopes.
namespace test_csgo {
namespace cs = gamecoordinator::csgo;

template <class T> T read(GC &gc, uint32 type, bool wrapped = false, uint64 job = kJobIdNil) {
    std::string frame;
    auto actual = receive(gc, wrapped, &frame);
    if (actual != type)
        std::fprintf(stderr, "CS:GO received %u, expected %u\n", actual, type);
    REQUIRE(actual == type);
    GcDecodedPacket packet;
    REQUIRE(DecodeDirectGcPacket(0, 0, type | kProtoMask, frame.data(), frame.size(), packet));
    REQUIRE(packet.has_target_job == (job != kJobIdNil));
    if (packet.has_target_job)
        REQUIRE(packet.target_job_id == job);
    T result;
    REQUIRE(result.ParseFromString(packet.body));
    return result;
}

void empty(GC &gc) {
    uint32 size{};
    REQUIRE(!gc.IsMessageAvailable(&size));
}

cs::CMsgSOCacheSubscribed hello(GC &client, uint64 owner, bool wrapped, bool fixtures) {
    send_request(client, 4006, wrapped);
    auto welcome = read<cs::CMsgClientWelcome>(client, 4004, wrapped);
    REQUIRE(welcome.has_version() && welcome.version() == 0 && welcome.rtime32_gc_welcome_timestamp());
    REQUIRE(welcome.outofdate_subscribed_caches_size() == 1);
    const auto &cache = welcome.outofdate_subscribed_caches(0);
    REQUIRE(cache.owner() == owner && cache.owner_soid().type() == 1 && cache.owner_soid().id() == owner);
    REQUIRE(cache.objects_size() == 4 && cache.version());
    REQUIRE(cache.objects(0).type_id() == 1 && cache.objects(1).type_id() == 2);
    REQUIRE(cache.objects(2).type_id() == 7 && cache.objects(3).type_id() == 43);
    cs::CMsgCStrike15Welcome game;
    REQUIRE(game.ParseFromString(welcome.game_data()) && game.has_store_item_hash());
    auto profile = read<cs::CMsgGCCStrike15_v2_MatchmakingGC2ClientHello>(client, 9110, wrapped);
    REQUIRE(profile.SerializeAsString() == welcome.game_data2());
    REQUIRE(profile.account_id() == static_cast<uint32>(owner));
    REQUIRE(profile.has_vac_banned() && !profile.has_penalty_seconds());
    auto ranks = read<cs::CMsgGCCStrike15_v2_ClientGCRankUpdate>(client, 9194, wrapped);
    REQUIRE(ranks.rankings_size() == 3 && ranks.rankings(0).rank_type_id() == 6);
    REQUIRE(ranks.rankings(1).rank_type_id() == 7 && ranks.rankings(2).rank_type_id() == 10);
    if (fixtures) {
        REQUIRE(profile.player_level() == 17 && profile.player_cur_xp() == 777);
        REQUIRE(profile.commendation().cmd_teaching() == 6 && profile.ranking().wins() == 15);
        REQUIRE(ranks.rankings(0).rank_id() == 9 && ranks.rankings(1).rank_id() == 5 &&
                ranks.rankings(2).rank_id() == 2);
        REQUIRE(welcome.txn_country_code() == "CN" && welcome.currency() == 23);
        cs::CSOPersonaDataPublic persona;
        REQUIRE(cache.objects(1).object_data_size() == 1);
        REQUIRE(persona.ParseFromString(cache.objects(1).object_data(0)) && persona.player_level() == 17);
    }
    empty(client);
    return cache;
}

void server_hello(GC &server, bool wrapped) {
    send_request(server, 4007, wrapped);
    auto welcome = read<cs::CMsgClientWelcome>(server, 4005, wrapped);
    cs::CMsgCStrike15Welcome game;
    REQUIRE(game.ParseFromString(welcome.game_data()) && game.gscookieid() == 0x293A206F6C6C6548ULL);
    REQUIRE(welcome.rtime32_gc_welcome_timestamp() && !welcome.has_game_data2());
}

cs::CSOEconItem find(const cs::CMsgSOCacheSubscribed &cache, uint32 low) {
    for (const auto &bytes : cache.objects(0).object_data()) {
        cs::CSOEconItem item;
        REQUIRE(item.ParseFromString(bytes));
        if (static_cast<uint32>(item.id()) == low)
            return item;
    }
    return {};
}

cs::CSOEconItem update(GC &gc, uint64 owner, bool wrapped = false) {
    auto changes = read<cs::CMsgSOMultipleObjects>(gc, 26, wrapped);
    REQUIRE(changes.owner_soid().id() == owner && changes.objects_modified_size() == 1);
    REQUIRE(changes.objects_modified(0).type_id() == 1);
    cs::CSOEconItem item;
    REQUIRE(item.ParseFromString(changes.objects_modified(0).object_data()));
    return item;
}

uint32 attr(const cs::CSOEconItem &item, int def) {
    for (const auto &a : item.attribute()) {
        if (a.def_index() != static_cast<uint32>(def))
            continue;
        REQUIRE(a.value_bytes().size() == 4);
        uint32 value;
        std::memcpy(&value, a.value_bytes().data(), 4);
        return value;
    }
    return UINT32_MAX;
}

void equip(GC &gc, uint64 id, uint32 cls, uint32 slot, bool wrapped = false) {
    cs::CMsgAdjustItemEquippedState equip;
    equip.set_item_id(id);
    equip.set_new_class(cls);
    equip.set_new_slot(slot);
    send_request(gc, 1059, wrapped, equip.SerializeAsString());
}

void legacy(GC &gc, uint32 type, uint64 first, uint64 second, const std::string &extra = {}) {
    std::string data("\x01\0", 2);
    AppendFixed64LE(data, kJobIdNil);
    AppendFixed64LE(data, kJobIdNil);
    AppendFixed64LE(data, first);
    AppendFixed64LE(data, second);
    data.append(extra);
    REQUIRE(gc.SendMessage_(type, data.data(), data.size()) == k_EGCResultOK);
}

void destroyed(GC &gc, uint64 id) {
    auto change = read<cs::CMsgSOSingleObject>(gc, 23);
    cs::CSOEconItem item;
    REQUIRE(item.ParseFromString(change.object_data()) && item.id() == id);
}

void customization(GC &gc, uint32 type, uint64 id) {
    auto notice = read<cs::CMsgGCItemCustomizationNotification>(gc, 1090);
    REQUIRE(notice.request() == type && notice.item_id_size() == 1 && notice.item_id(0) == id);
}

#include "csgo_inventory_tests.h"

void test_server_recovery(GC &server, GC &client, uint64 owner, uint64 weapon, uint64 other) {
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    auto checkLoadout = [&](bool wrapped, uint32 position) {
        auto loadout = read<cs::CMsgSOCacheSubscribed>(server, 24, wrapped);
        REQUIRE(loadout.owner() == owner && loadout.objects(0).object_data_size() == 1);
        const auto item = find(loadout, 1);
        REQUIRE(item.id() == weapon && item.inventory() == position);
        empty(server);
    };
    // The first real server hello may arrive before or after the provisional
    // direct welcome and subscription have been read.
    for (bool consumeDirect : {false, true}) {
        server.shutdown_gc();
        REQUIRE(!server.is_gc_initialized());
        server.on_client_connected(CSteamID(owner));
        REQUIRE(server.is_gc_initialized());
        if (consumeDirect) {
            read<cs::CMsgClientWelcome>(server, 4005);
            checkLoadout(false, 1);
        }
        server_hello(server, true);
        checkLoadout(true, 1);
        server_hello(server, true);
        empty(server);
        if (!consumeDirect) {
            server.on_client_disconnected(CSteamID(owner));
            REQUIRE(read<cs::CMsgSOCacheUnsubscribed>(server, 25, true).owner() == owner);
        }
    }

    Common_Message event;
    event.set_source_id(owner);
    auto transport = [&](Low_Level::Types type) {
        event.mutable_low_level()->set_type(type);
        server.csgo_coordinator()->OnNetworkMessage(event);
        server.csgo_coordinator()->OnRunCallbacks();
    };
    transport(Low_Level::DISCONNECT);
    REQUIRE(read<cs::CMsgSOCacheUnsubscribed>(server, 25, true).owner() == owner);
    transport(Low_Level::DISCONNECT);
    empty(server);
    cs::CMsgIncrementKillCountAttribute increment;
    increment.set_killer_account_id(static_cast<uint32>(owner));
    increment.set_item_id(weapon);
    increment.set_amount(2);
    auto kill = [&] { send_request(server, 1074, true, increment.SerializeAsString()); };
    kill();
    empty(client);
    // Reconnection must fetch the current snapshot even if the game never
    // called on_client_connected again. A replay of the old cache would be stale.
    cs::CMsgSetItemPositions move;
    auto *position = move.add_item_positions();
    position->set_item_id(weapon);
    position->set_position(42);
    send_request(client, 1077, true, move.SerializeAsString());
    REQUIRE(update(client, owner, true).inventory() == 42);
    empty(server);
    transport(Low_Level::CONNECT);
    checkLoadout(true, 42);
    transport(Low_Level::CONNECT);
    empty(server);
    increment.set_item_id(other); // unequipped
    kill();
    empty(client);
    increment.set_item_id(weapon);
    kill();
    REQUIRE(attr(update(client, owner, true), 80) == 14);
    REQUIRE(attr(update(server, owner, true), 80) == 14);
    server.on_client_disconnected(CSteamID(owner));
    REQUIRE(read<cs::CMsgSOCacheUnsubscribed>(server, 25, true).owner_soid().id() == owner);
    transport(Low_Level::CONNECT);
    empty(server);
    kill();
    empty(client);
}

void run(Steam_Client &sc, uint32 app) {
    auto &client = *sc.steam_game_coordinator;
    auto &server = *sc.steam_gameserver_game_coordinator;
    const auto owner = sc.settings_client->get_local_steam_id().ConvertToUint64();
    if (std::getenv("GC_TEST_CSGO_IMPORT")) {
        // The harness uses an isolated directory with no csgo/inventory.txt.
        client.shutdown_gc();
        REQUIRE(!sc.local_storage->file_exists("", "items.json"));
        nlohmann::json previous = nlohmann::json::parse(R"json(
          {"9":{"definition":16,"inventory_pos":38,"custom_name":"Legacy",
                "equip_states":[{"class":3,"slot":14}],
                "attributes":[{"definition":80,"value_int":77},{"definition":111,"value_string":"AttrName"}]}}
        )json");
        REQUIRE(sc.local_storage->write_json_file("", "items.json", previous));
        client.initialize_gc();
        auto item = find(hello(client, owner, false, false), 9);
        REQUIRE(item.def_index() == 16 && item.inventory() == 38 && attr(item, 80) == 77);
        REQUIRE(item.equipped_state_size() == 1 && item.equipped_state(0).new_slot() == 14);
        int nameAttrs = 0;
        for (const auto &a : item.attribute())
            if (a.def_index() == 111)
                ++nameAttrs;
        REQUIRE(nameAttrs == 1);
        nlohmann::json after;
        REQUIRE(sc.local_storage->load_json_file("", "items.json", after) && previous == after);
        std::puts("[PASS] CS:GO previous GBE items.json import");
        return;
    }
    const bool fixtures = std::getenv("GC_TEST_CSGO") != nullptr;
    static_assert(cs::CSOEconItem::kRarityFieldNumber == 19);
    static_assert(cs::CMsgGCCStrike15_v2_MatchmakingGC2ClientHello::kVacBannedFieldNumber == 6);
    static_assert(cs::CMsgClientWelcome::kOutofdateSubscribedCachesFieldNumber == 3);
    static_assert(cs::CMsgClientWelcome::kGameData2FieldNumber == 6);
    cs::CMsgSOCacheSubscribed cache;
    for (bool wrapped : {false, true}) {
        cache = hello(client, owner, wrapped, fixtures);
        server_hello(server, wrapped);
        send_request(client, 9109, wrapped);
        REQUIRE(read<cs::CMsgGCCStrike15_v2_MatchmakingGC2ClientHello>(client, 9110, wrapped).account_id() ==
                static_cast<uint32>(owner));
        send_request(client, 4006, wrapped, std::string("\x80", 1));
        send_request(client, 4007, wrapped);
        send_request(server, 4006, wrapped);
        empty(client);
        empty(server);
    }
    std::string frame;
    AppendFixed32LE(frame, 9109 | kProtoMask);
    AppendFixed32LE(frame, 9);
    AppendProtoFixed64(frame, 10, 123);
    REQUIRE(client.SendMessage_(9109 | kProtoMask, frame.data(), frame.size()) == k_EGCResultOK);
    read<cs::CMsgGCCStrike15_v2_MatchmakingGC2ClientHello>(client, 9110, false, 123);
    std::printf("[PASS] CS:GO %u direct/wrapped hello, rank, profile and job IDs\n", app);
    if (!fixtures)
        return;

    test_auto_inventory(owner);
    std::puts("[PASS] CS:GO automatic inventory, merge, equip, server filtering and reload");
    test_partial_save(owner);
    test_schema_fallbacks();
    test_legacy_crafting();
    std::puts("[PASS] CS:GO partial save protection, schema fallback, crate series bounds and legacy trade-ups");
    REQUIRE(cache.objects(0).object_data_size() == 19);
    const auto weapon = find(cache, 1);
    const auto other = find(cache, 2).id();
    REQUIRE(weapon.def_index() == 7 && weapon.rarity() == 6 && weapon.equipped_state_size() == 1);
    REQUIRE(attr(weapon, 80) == 12 && attr(weapon, 6) == 0x42180000u);
    test_server_recovery(server, client, owner, weapon.id(), other);
    std::puts("[PASS] CS:GO late server hello, transport reconnect and player removal");

    cs::CMsgGCCStrike15_v2_ClientRequestJoinServerData join;
    join.set_server_ip(0x7f000001);
    join.set_server_port(27015);
    join.set_serverid(12345);
    send_request(client, 9164, false, join.SerializeAsString());
    auto data = read<cs::CMsgGCCStrike15_v2_ClientRequestJoinServerData>(client, 9164);
    REQUIRE(data.res().serverid() == 12345 && data.res().server_address() == "127.0.0.1:27015");
    REQUIRE(data.res().reservationid() == 0x293A206F6C6C6548ULL);
    cs::CMsgGCCStrike15_v2_Party_Register lobby;
    lobby.set_id(321);
    send_request(client, 9189, true, lobby.SerializeAsString());
    REQUIRE(read<cs::CMsgGCCStrike15_v2_Party_Register>(client, 9189, true).id() == 321);

    equip(client, 0xF000000000000000ULL, 3, 2); // zero defIndex default item must be rejected
    empty(client);
    equip(client, 0, 3, 2);
    REQUIRE(read<cs::CMsgSOSingleObject>(client, 23).type_id() == 43);
    equip(client, other, 3, 14, true);
    auto second = update(client, owner, true);
    REQUIRE(second.id() == other && second.equipped_state_size() == 1 &&
            second.equipped_state(0).new_slot() == 14);
    cs::CMsgSetItemPositions move;
    auto *entry = move.add_item_positions();
    entry->set_item_id(other);
    entry->set_position(55);
    send_request(client, 1100, false, move.SerializeAsString()); // TF2 ID must be ignored
    empty(client);
    send_request(client, 1077, false, move.SerializeAsString());
    REQUIRE(update(client, owner).inventory() == 55);

    const auto nameTag = find(cache, 4).id();
    legacy(client, 1006, other, weapon.id(), std::string("\0Test\0", 6));
    legacy(client, 1006, nameTag, weapon.id(), "truncated");
    empty(client);
    legacy(client, 1006, nameTag, weapon.id(), std::string("\0Test\0", 6));
    destroyed(client, nameTag);
    REQUIRE(update(client, owner).id() == weapon.id());
    customization(client, 1006, weapon.id());

    cs::CMsgApplySticker sticker;
    sticker.set_sticker_item_id(find(cache, 3).id());
    sticker.set_item_item_id(weapon.id());
    sticker.set_sticker_slot(99);
    send_request(client, 1086, false, sticker.SerializeAsString());
    empty(client);
    sticker.set_sticker_slot(0);
    send_request(client, 1086, false, sticker.SerializeAsString());
    destroyed(client, sticker.sticker_item_id());
    REQUIRE(attr(update(client, owner), 113) == 567);
    customization(client, cs::k_EGCItemCustomizationNotification_ApplySticker, weapon.id());

    const auto crate = find(cache, 5).id(), key = find(cache, 6).id();
    legacy(client, 1007, other, crate); // a valid item that is not a key
    legacy(client, 1007, 0, crate);
    legacy(client, 1007, UINT64_MAX, crate);
    empty(client);
    legacy(client, 1007, key, crate);
    std::set<uint64> consumed;
    for (int n = 0; n < 2; ++n) {
        auto change = read<cs::CMsgSOSingleObject>(client, 23);
        cs::CSOEconItem item;
        REQUIRE(item.ParseFromString(change.object_data()));
        consumed.insert(item.id());
    }
    REQUIRE(consumed == (std::set<uint64>{key, crate}));
    auto created = read<cs::CMsgSOSingleObject>(client, 21);
    cs::CSOEconItem drop;
    REQUIRE(drop.ParseFromString(created.object_data()) && drop.def_index() == 7 && drop.origin() == 8);
    REQUIRE(attr(drop, 80) == 0 && attr(drop, 6) == 0x42180000u);
    customization(client, 1007, drop.id());
    read<cs::CMsgRequestInventoryRefresh>(client, 1008);

    client.shutdown_gc();
    client.initialize_gc();
    auto saved = hello(client, owner, false, true);
    REQUIRE(saved.objects(3).object_data_size() == 0 && attr(find(saved, 1), 80) == 14);
    REQUIRE(saved.objects(0).object_data_size() == 16 && find(saved, 2).inventory() == 55);
    REQUIRE(find(saved, 2).equipped_state_size() == 1 && find(saved, 1).rarity() == 6);
    REQUIRE(find(saved, static_cast<uint32>(drop.id())).id() == drop.id());
    cs::CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockRequest query;
    query.set_param_a(weapon.id());
    send_request(client, 9156, false, query.SerializeAsString());
    auto preview = read<cs::CMsgGCCStrike15_v2_Client2GCEconPreviewDataBlockResponse>(client, 9157);
    REQUIRE(preview.iteminfo().customname() == "Test" && preview.iteminfo().paintindex() == 38);
    REQUIRE(preview.iteminfo().stickers_size() == 1 && preview.iteminfo().stickers(0).sticker_id() == 567);
    REQUIRE(preview.iteminfo().paintwear() == 0x3e800000u); // 0.25f, raw bits
    sticker.clear_sticker_item_id();
    bool removed = false;
    for (int i = 0; i < 11; ++i) {
        send_request(client, 1086, false, sticker.SerializeAsString());
        if (attr(update(client, owner), 113) == UINT32_MAX) {
            customization(client, cs::k_EGCItemCustomizationNotification_RemoveSticker, weapon.id());
            removed = true;
            break;
        }
    }
    REQUIRE(removed);
    send_request(client, 1086, false, sticker.SerializeAsString());
    empty(client);

    cs::CMsgCasketItem casket;
    casket.set_casket_item_id(find(saved, 7).id());
    casket.set_item_item_id(other);
    send_request(client, 1093, false, casket.SerializeAsString());
    empty(client);
    send_request(client, 1092, false, casket.SerializeAsString());
    REQUIRE(read<cs::CMsgSOMultipleObjects>(client, 26).objects_modified_size() == 2);
    customization(client, 1013, casket.casket_item_id());
    equip(client, other, 3, 14);
    entry->set_position(56);
    send_request(client, 1077, false, move.SerializeAsString());
    legacy(client, 1006, 0, other, std::string("\0NoCasket\0", 10));
    empty(client);
    // Sealed spray inside a casket must not be unsealed.
    cs::CMsgCasketItem sprayCasket;
    sprayCasket.set_casket_item_id(find(saved, 7).id());
    sprayCasket.set_item_item_id(find(saved, 8).id());
    send_request(client, 1092, false, sprayCasket.SerializeAsString());
    REQUIRE(read<cs::CMsgSOMultipleObjects>(client, 26).objects_modified_size() == 2);
    customization(client, 1013, sprayCasket.casket_item_id());
    cs::CMsgUseItem useCasketed;
    useCasketed.set_item_id(find(saved, 8).id());
    send_request(client, 1025, false, useCasketed.SerializeAsString());
    empty(client);
    send_request(client, 1093, false, sprayCasket.SerializeAsString());
    REQUIRE(read<cs::CMsgSOMultipleObjects>(client, 26).objects_modified_size() == 2);
    customization(client, 1014, sprayCasket.casket_item_id());
    client.shutdown_gc();
    client.initialize_gc();
    auto closed = hello(client, owner, false, true);
    REQUIRE(!find(closed, 2).id() && attr(find(closed, 7), 270) == 1);
    send_request(client, 1094, false, casket.SerializeAsString());
    cs::CSOEconItem stored;
    REQUIRE(stored.ParseFromString(read<cs::CMsgSOSingleObject>(client, 21).object_data()));
    REQUIRE(stored.id() == other && stored.inventory() == 55 && stored.equipped_state_size() == 0 &&
            attr(stored, 272) == 7);
    customization(client, 1012, casket.casket_item_id());
    send_request(client, 1093, false, casket.SerializeAsString());
    REQUIRE(read<cs::CMsgSOMultipleObjects>(client, 26).objects_modified_size() == 2);
    customization(client, 1014, casket.casket_item_id());

    cs::CMsgUseItem use;
    use.set_item_id(find(saved, 8).id());
    send_request(client, 1025, false, use.SerializeAsString());
    destroyed(client, use.item_id());
    cs::CSOEconItem spray;
    REQUIRE(spray.ParseFromString(read<cs::CMsgSOSingleObject>(client, 21).object_data()));
    REQUIRE(spray.def_index() == 1349 && attr(spray, 232) == 50);
    REQUIRE(spray.equipped_state_size() == 1 && spray.equipped_state(0).new_slot() == 56);
    customization(client, cs::k_EGCItemCustomizationNotification_GraffitiUnseal, spray.id());

    // A trade-up must consume ten distinct items, all from collections with a higher grade.
    auto craft = [&](bool duplicate, bool deadEnd) {
        std::string request("\x01\0", 2);
        AppendFixed64LE(request, kJobIdNil);
        AppendFixed64LE(request, kJobIdNil);
        AppendFixed32LE(request, 10u << 16);
        for (uint32 i = 10; i < 20; ++i) {
            const uint32 low = duplicate ? 10 : (deadEnd && i == 19 ? 20 : i);
            AppendFixed64LE(request, find(saved, low).id());
        }
        REQUIRE(client.SendMessage_(1002, request.data(), request.size()) == k_EGCResultOK);
    };
    craft(true, false);
    empty(client);
    craft(false, true);
    empty(client);
    craft(false, false);
    std::set<uint64> traded;
    for (int i = 0; i < 10; ++i) {
        cs::CSOEconItem input;
        REQUIRE(input.ParseFromString(read<cs::CMsgSOSingleObject>(client, 23).object_data()));
        traded.insert(input.id());
    }
    for (uint32 i = 10; i < 20; ++i)
        REQUIRE(traded.count(find(saved, i).id()) == 1);
    cs::CSOEconItem output;
    REQUIRE(output.ParseFromString(read<cs::CMsgSOSingleObject>(client, 21).object_data()));
    REQUIRE(output.def_index() == 16 && output.rarity() == 4);
    std::string tradeResponse;
    REQUIRE(receive(client, false, &tradeResponse) == 1003 && tradeResponse.size() == 34);
    uint64 resultId;
    std::memcpy(&resultId, tradeResponse.data() + 26, sizeof(resultId));
    REQUIRE(resultId == output.id());
    legacy(client, 1004, drop.id(), 0);
    destroyed(client, drop.id());

    send_request(client, 1050, false);
    auto legacyCache = read<cs::CMsgSOCacheSubscribed>(client, 24);
    REQUIRE(find(legacyCache, 1).custom_name() == "Test" && find(legacyCache, 1).attribute(0).has_value());
    REQUIRE(!find(legacyCache, static_cast<uint32>(drop.id())).id());
    legacy(client, 1030, weapon.id(), 0);
    REQUIRE(update(client, owner).custom_name().empty());
    customization(client, 1030, weapon.id());
    legacy(client, 1030, weapon.id(), 0);
    empty(client);
    std::printf("[PASS] CS:GO %u offline loadout, StatTrak, skins, names, stickers, crate, storage, spray, "
                "trade-up, persistence and refresh\n",
                app);
}

// Run two GBE processes with different saves, Steam IDs and loopback TCP sockets.
void lan(Steam_Client &sc, bool host) {
    using namespace std::chrono;
    auto &gc = *(host ? sc.steam_gameserver_game_coordinator : sc.steam_game_coordinator);
    const uint64 guest = 76561198000000002ULL;
    auto wait = [&](uint32 expected) {
        const auto deadline = steady_clock::now() + seconds(18);
        uint32 front{};
        while (!gc.peek_front_incoming_message(&front, nullptr)) {
            sc.RunCallbacks(true, true);
            if (steady_clock::now() >= deadline) {
                std::fprintf(stderr, "CS:GO %s timed out waiting for %u\n", host ? "host" : "guest", expected);
                REQUIRE(false);
            }
            std::this_thread::sleep_for(milliseconds(10));
        }
        REQUIRE(front == expected);
    };
    if (host) {
        gc.initialize_gc();
        server_hello(gc, false);
        gc.on_client_connected(CSteamID(guest));
        wait(24);
        auto cache = read<cs::CMsgSOCacheSubscribed>(gc, 24);
        REQUIRE(cache.owner_soid().id() == guest && cache.objects_size() == 3);
        REQUIRE(cache.objects(0).object_data_size() == 1 && !find(cache, 2).id());
        REQUIRE(cache.objects(2).type_id() == 43 && cache.objects(2).object_data_size() == 1);
        auto rifle = find(cache, 1);
        REQUIRE(rifle.rarity() == 6 && attr(rifle, 80) == 12);
        cs::CMsgIncrementKillCountAttribute kill;
        kill.set_killer_account_id(static_cast<uint32>(guest));
        kill.set_item_id(rifle.id());
        kill.set_amount(1);
        send_request(gc, 1074, false, kill.SerializeAsString());
        wait(26);
        REQUIRE(attr(update(gc, guest), 80) == 13);
        wait(21);
        auto added = read<cs::CMsgSOSingleObject>(gc, 21);
        cs::CSOEconItem weapon;
        REQUIRE(added.owner_soid().id() == guest && weapon.ParseFromString(added.object_data()));
        REQUIRE(weapon.def_index() == 16 && weapon.equipped_state_size() == 1);
        wait(23);
        destroyed(gc, weapon.id());
        send_request(gc, 1074, false, kill.SerializeAsString());
        wait(26);
        REQUIRE(attr(update(gc, guest), 80) == 14);
        gc.on_client_disconnected(CSteamID(guest));
        REQUIRE(read<cs::CMsgSOCacheUnsubscribed>(gc, 25).owner_soid().id() == guest);
    } else {
        REQUIRE(sc.settings_client->get_local_steam_id().ConvertToUint64() == guest);
        auto cache = hello(gc, guest, false, true);
        wait(26);
        REQUIRE(attr(update(gc, guest), 80) == 13);
        const auto other = find(cache, 2).id();
        equip(gc, other, 3, 14);
        REQUIRE(update(gc, guest).equipped_state_size() == 1);
        equip(gc, other, 3, 65535);
        REQUIRE(update(gc, guest).equipped_state_size() == 0);
        wait(26);
        REQUIRE(attr(update(gc, guest), 80) == 14);
        // Flush the last snapshot before exiting.
        for (int i = 0; i < 50; ++i) {
            sc.RunCallbacks(true, true);
            std::this_thread::sleep_for(milliseconds(10));
        }
    }
    std::printf("[PASS] CS:GO %u LAN equipment, StatTrak and unsubscribe\n",
                sc.settings_client->get_local_game_id().AppID());
}
} // namespace test_csgo
