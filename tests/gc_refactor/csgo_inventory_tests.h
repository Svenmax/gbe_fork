// Included by csgo_integration.h inside test_csgo. All paths are in the isolated test directory.
void test_auto_inventory(uint64 owner) {
    using namespace gbe::csgo;
    const std::filesystem::path dir{"auto-inventory"};
    REQUIRE(std::filesystem::create_directory(dir));
    const auto save = dir / "save.txt";
    const auto schema = dir / "items_game.txt";
    // 7:38 has three wear icons. The unknown kit and unknown weapon are not rewards.
    REQUIRE(std::ofstream(schema) << R"kv(
        "items_game" {
            "items" {
                "7" { "name" "rifle" }
                "507" { "name" "knife" "prefab" "melee_unusual" "item_rarity" "ancient" }
                "5030" { "name" "gloves" "prefab" "hands_paintable" }
                "4619" { "name" "agent" "prefab" "customplayertradable" }
                "4620" { "name" "stock" "prefab" "customplayer" }
                "6101" { "name" "pin" "prefab" "commodity_pin" }
                "1209" { "name" "sticker" }
                "1348" { "name" "spray" }
                "4609" { "name" "patch" }
                "1314" { "name" "musickit" }
            }
            "paint_kits" {
                "38" { "name" "paint" "wear_remap_min" "0.05" "wear_remap_max" "0.4" }
                "39" { "name" "unused" }
            }
            "alternate_icons2" { "weapon_icons" {
                "458904" { "icon_path" "rifle_paint_light" }
                "458905" { "icon_path" "rifle_paint_medium" }
                "458906" { "icon_path" "rifle_paint_heavy" }
                "458960" { "icon_path" "bad_kit" }
                "524440" { "icon_path" "bad_weapon" }
                "33226904" { "icon_path" "knife_paint_light" }
                "329646232" { "icon_path" "gloves_paint_light" }
            }}
            "sticker_kits" {
                "0" { "name" "default" }
                "1" { "name" "sticker_one" "sticker_material" "one" }
                "2" { "name" "team_graffiti" "sticker_material" "two" }
                "3" { "name" "spray_blue" "sticker_material" "three" }
                "4" { "name" "patch_one" "patch_material" "four" }
            }
            "music_definitions" { "1" { "name" "valve_default" } "3" { "name" "kit" } }
        })kv");
    REQUIRE(std::ofstream(save) << R"kv("version" "12" "items" {
        "42" { "def_index" "7" "inventory" "2" "custom_name" "Keep"
               "attributes" { "6" "38" "7" "55" } "equipped_state" { "2" "15" } }
    })kv");
    auto load = [&](GCConfig &config, bool equip) {
        gbe::csgo::Inventory inventory(owner, config, save);
        inventory.GenerateCosmetics();
        cs::CMsgSOCacheSubscribed cache;
        inventory.BuildCacheSubscription(cache, 1, false);
        const auto original = find(cache, 42);
        cs::CEconItemPreviewDataBlock preview;
        REQUIRE(inventory.Preview(original.id(), preview) && preview.customname() == "Keep");
        REQUIRE(original.inventory() == 2);
        REQUIRE(original.equipped_state_size() == 1 && attr(original, 7) == 0x425c0000u);
        if (equip) {
            REQUIRE(inventory.EquipItem(find(cache, 46).id(), 3, 0).changed);
            cs::CMsgSOCacheSubscribed server;
            inventory.BuildCacheSubscription(server, 1, true);
            REQUIRE(server.objects(0).object_data_size() == 2);
        }
        return cache;
    };
    GCConfig disabled(dir);
    disabled.m_itemSchemaPath = schema;
    REQUIRE(load(disabled, false).objects(0).object_data_size() == 1);
    REQUIRE(std::ofstream(dir / "config.txt") << R"kv("auto_inventory" {
        "enabled" "1" "stattrak" "1" "seed" "12" "wear" "0.01" "pins" "0" "store_stickers" "0" })kv");
    GCConfig config(dir);
    config.m_itemSchemaPath = schema;
    REQUIRE(load(config, false).version() == 13);
    auto cache = load(config, true);
    REQUIRE(cache.objects(0).object_data_size() == 14);
    REQUIRE(find(cache, 43).def_index() == 7 && attr(find(cache, 43), 80) == 0);
    REQUIRE(find(cache, 44).def_index() == 507 && attr(find(cache, 44), 6) == UINT32_MAX);
    REQUIRE(find(cache, 45).def_index() == 507 && attr(find(cache, 45), 80) == 0);
    REQUIRE(find(cache, 46).quality() == 3 && attr(find(cache, 46), 6) == 0x42180000u);
    REQUIRE(attr(find(cache, 46), 7) == 0x41400000u && attr(find(cache, 46), 8) == 0x3d4ccccdu);
    REQUIRE(attr(find(cache, 47), 80) == 0);
    REQUIRE(find(cache, 48).def_index() == 1209 && attr(find(cache, 48), 113) == 1);
    REQUIRE(attr(find(cache, 49), 166) == 3 && attr(find(cache, 50), 81) == 1);
    REQUIRE(find(cache, 51).def_index() == 1348 && find(cache, 52).def_index() == 1348);
    REQUIRE(find(cache, 53).def_index() == 4609 && find(cache, 54).def_index() == 4619);
    REQUIRE(find(cache, 55).def_index() == 5030 && find(cache, 55).quality() == 3);
    std::unordered_set<uint32> positions;
    for (const auto &data : cache.objects(0).object_data()) {
        cs::CSOEconItem item;
        REQUIRE(item.ParseFromString(data) && item.inventory() && positions.insert(item.inventory()).second);
    }
    auto reloaded = load(config, false);
    REQUIRE(reloaded.objects(0).object_data_size() == 14 && reloaded.version() == 14);
    REQUIRE(find(reloaded, 46).equipped_state_size() == 1);
    config.m_autoInventory.pins = true;
    REQUIRE(load(config, false).objects(0).object_data_size() == 15);

    // A large collection loads only storage units on login. Extracting a
    // sticker must neither duplicate it nor regenerate the boxes on restart.
    config.m_autoInventory.storeStickers = true;
    {
        std::ofstream out(schema);
        out << R"kv("items_game" { "items" {
            "1201" { "name" "casket" } "1209" { "name" "sticker" }
        } "sticker_kits" { )kv";
        for (int i = 1; i <= 501; ++i)
            out << '"' << i << R"kv(" { "name" "kit)kv" << i << R"kv(" "sticker_material" "one" })kv";
        REQUIRE(out << "}}");
    }
    const auto storageSave = dir / "storage.txt";
    {
        gbe::csgo::Inventory inventory(owner, config, storageSave);
        inventory.GenerateCosmetics();
        cs::CMsgSOCacheSubscribed initial;
        inventory.BuildCacheSubscription(initial, 1, false);
        REQUIRE(!std::filesystem::exists(storageSave));
        REQUIRE(initial.objects(0).object_data_size() == 2);
        const auto box = find(initial, 1);
        REQUIRE(box.def_index() == 1201 && attr(box, 270) == 500 && attr(find(initial, 2), 270) == 1);
        REQUIRE(inventory.LoadCasketContents(box.id()).client.created.size() == 500);
        REQUIRE(inventory.LoadCasketContents(box.id()).client.created.empty());
        REQUIRE(inventory.CasketItemExtract(box.id(), ComposeItemId(static_cast<uint32>(owner), 3)).changed);
    }
    {
        gbe::csgo::Inventory inventory(owner, config, storageSave);
        inventory.GenerateCosmetics();
        cs::CMsgSOCacheSubscribed restored;
        inventory.BuildCacheSubscription(restored, 1, false);
        REQUIRE(restored.objects(0).object_data_size() == 3);
        REQUIRE(attr(find(restored, 1), 270) == 499 && attr(find(restored, 3), 113) == 1);
        REQUIRE(inventory.LoadCasketContents(find(restored, 1).id()).client.created.size() == 499);
    }
    config.m_autoInventory.storeStickers = false;
    gbe::csgo::Inventory loose(owner, config, dir / "loose.txt");
    loose.GenerateCosmetics();
    cs::CMsgSOCacheSubscribed visible;
    loose.BuildCacheSubscription(visible, 1, false);
    REQUIRE(visible.objects(0).object_data_size() == 501);
    std::filesystem::remove_all(dir);
}

void test_partial_save(uint64 owner) {
    const gbe::csgo::GCConfig config("steam_settings/csgo");
    const std::filesystem::path path = "partial-inventory.txt";
    REQUIRE(!std::filesystem::exists(path));
    for (const auto *invalid : {R"("2" { "def_index" "typo" "custom_name" "RecoverMe" } })",
                                R"("2" { "attributes" { "6" "38" } } })",
                                R"(} "default_equips" { "0" { "class_id" "3" "slot_id" "2" } })"}) {
        const std::string original = std::string{R"("items" { "1" { "def_index" "7" } )"} + invalid;
        REQUIRE(std::ofstream(path, std::ios::binary) << original);
        gbe::csgo::Inventory inventory(owner, config, path);
        cs::CMsgSOCacheSubscribed cache;
        inventory.BuildCacheSubscription(cache, 1, false);
        REQUIRE(cache.objects(0).object_data_size() == 1 && cache.objects(3).object_data_size() == 0);
        REQUIRE(inventory.EquipItem(find(cache, 1).id(), 3, 14).changed);
        std::ifstream input(path, std::ios::binary);
        const std::string saved((std::istreambuf_iterator<char>(input)), {});
        REQUIRE(saved == original);
    }
    std::filesystem::remove(path);
}

void test_schema_fallbacks() {
    using gbe::csgo::ItemDefIndex;
    using gbe::csgo::ItemSchema;
    const std::filesystem::path dir{"csgo-schema"};
    REQUIRE(std::filesystem::create_directory(dir));
    gbe::csgo::GCConfig config(dir);
    config.m_itemSchemaPath = dir / "items_game.txt";
    const auto write = [](const std::filesystem::path &path, const char *data) {
        std::ofstream file(path);
        file << data;
        file.close();
        REQUIRE(file.good());
    };
    write(config.m_itemSchemaPath, R"kv(
        "items_game" {
            "attributes" { "68" { "name" "series" "stored_as_integer" "1" } }
            "items" {
                "7" { "name" "rifle" }
                "4001" { "attributes" { "series" "1" } }
                "4002" { "associated_items" { "5020" "1" } "attributes" { "series" "4294967297" } }
                "4003" { "attributes" { "series" "4294967295" } }
                "4004" { "attributes" { "series" "-1" } }
            }
            "client_loot_lists" { "test_case" { "rifle" "1" } }
            "revolving_loot_lists" { "1" "test_case" }
        }
    )kv");
    constexpr auto crate = ItemDefIndex{4001};
    constexpr auto overflow = ItemDefIndex{4002};
    constexpr auto extra = ItemDefIndex{4005};
    write(config.m_extraSchemaPath, R"("items_game" { "items" { "4005" { "attributes" { "series" "1" } } } })");
    const ItemSchema merged(config);
    REQUIRE(merged.GetCrateLootList(crate) && merged.GetCrateLootList(extra));
    REQUIRE(!merged.GetCrateLootList(overflow));
    REQUIRE(merged.GetCrateSupplyCrateSeries(overflow) == 0);
    REQUIRE(merged.GetCrateSupplyCrateSeries(ItemDefIndex{4003}) == UINT32_MAX);
    REQUIRE(merged.GetCrateSupplyCrateSeries(ItemDefIndex{4004}) == 0);

    write(config.m_initialInventory, R"("items" { "1" { "def_index" "4002" } "2" { "def_index" "5020" } })");
    gbe::csgo::Inventory inventory(123, config, {});
    const auto crateId = gbe::csgo::ComposeItemId(123, 1);
    const auto keyId = gbe::csgo::ComposeItemId(123, 2);
    REQUIRE(!inventory.UnlockCrate(crateId, keyId).changed);
    cs::CEconItemPreviewDataBlock preview;
    REQUIRE(inventory.Preview(crateId, preview) && inventory.Preview(keyId, preview));

    // Cover an incomplete file and a valid file whose scalar conflicts with a base block.
    for (const char *bad : {R"("items_game" {)", R"("items_game" { "client_loot_lists" "bad" })"}) {
        write(config.m_extraSchemaPath, bad);
        const ItemSchema fallback(config);
        REQUIRE(fallback.GetCrateLootList(crate));
        REQUIRE(!fallback.GetCrateLootList(overflow));
    }
    std::filesystem::remove(config.m_initialInventory);
    std::filesystem::remove(config.m_itemSchemaPath);
    std::filesystem::remove(config.m_extraSchemaPath);
    std::filesystem::remove(dir);
}

void test_legacy_crafting() {
    const std::filesystem::path dir = "legacy-trade-up";
    REQUIRE(std::filesystem::create_directory(dir));
    gbe::csgo::GCConfig config(dir);
    config.m_itemSchemaPath = dir / "items_game.txt";
    // Treating both finishes as Common would turn ten rare inputs into one uncommon output.
    std::ofstream(config.m_itemSchemaPath) << R"kv("items_game"
    {
        "items" { "7" { "name" "rifle" } }
        "paint_kits" { "38" { "name" "low" } "39" { "name" "high" } }
        "paint_kits_rarity" { "low" "uncommon" "high" "rare" }
        "item_sets" { "test" { "items" { "[low]rifle" "1" "[high]rifle" "1" } } }
    })kv";

    constexpr uint32_t account = 123;
    std::vector<uint64_t> ids;
    for (uint32_t i = 1; i <= 10; ++i)
        ids.push_back(gbe::csgo::ComposeItemId(account, i));

    for (bool compact : {false, true}) {
        for (float paint : {38.0f, 39.0f}) {
            gbe::csgo::Inventory inventory(account, config, {});
            std::vector<Econ_Item> old;
            for (uint64_t i = 1; i <= 10; ++i) {
                auto &item = old.emplace_back();
                item.id = (i << (compact ? 20 : 32)) | account;
                item.def = 7;
                auto &kit = item.attributes.emplace_back();
                kit.def = 6;
                kit.type = Econ_Item_Attribute::ATTR_TYPE_FLOAT;
                kit.value_bytes.assign(reinterpret_cast<const char *>(&paint), sizeof(paint));
            }
            inventory.ImportLegacy(old, compact);
            cs::CEconItemPreviewDataBlock preview;
            REQUIRE(inventory.Preview(ids.front(), preview) && preview.rarity() == (paint == 38 ? 2u : 3u));
            uint64_t output{};
            auto result = inventory.CraftItem(ids, output);
            if (paint == 38) {
                REQUIRE(result.changed && inventory.Preview(output, preview));
                REQUIRE(preview.rarity() == 3 && preview.paintindex() == 39);
            } else {
                REQUIRE(!result.changed && !output);
                for (auto id : ids)
                    REQUIRE(inventory.Preview(id, preview));
            }
        }
    }

    // Saves migrated before a schema was available may still contain the fallback grade.
    const auto save = dir / "inventory-old.txt";
    {
        std::ofstream out(save);
        out << "\"items\" {\n";
        for (unsigned i = 1; i <= 10; ++i)
            out << '"' << i << R"kv(" { "def_index" "7" "rarity" "1" "attributes" { "6" "39" } })kv" << '\n';
        out << "}\n";
    }
    gbe::csgo::Inventory migrated(account, config, save);
    uint64_t output{};
    REQUIRE(!migrated.CraftItem(ids, output).changed && !output);
    cs::CEconItemPreviewDataBlock preview;
    for (auto id : ids)
        REQUIRE(migrated.Preview(id, preview) && preview.paintindex() == 39);
    std::filesystem::remove(save);
    std::filesystem::remove(config.m_itemSchemaPath);
    std::filesystem::remove(dir);
}
