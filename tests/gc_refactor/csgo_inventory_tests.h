// Included by csgo_integration.h inside test_csgo. All paths are in the isolated test directory.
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
