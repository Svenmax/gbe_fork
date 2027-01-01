// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_config.h"
#include "csgo_keyvalue.h"

namespace gbe::csgo {

GCConfig::GCConfig(const fs::path &directory)
    : m_itemSchemaPath("csgo/scripts/items/items_game.txt"), m_extraSchemaPath(directory / "items_extra.txt"),
      m_initialInventory(directory / "inventory.txt") {
    KeyValueRead configRead{directory / "config.txt"};
    if (!configRead.Good())
        return;

    const KeyValue &config = configRead.Root();
    auto schema = config.GetString("item_schema_path");
    if (!schema.empty())
        m_itemSchemaPath = fs::u8path(schema);

    if (const auto *section = config.GetSubkey("auto_inventory")) {
        auto &options = m_autoInventory;
        options.enabled = section->GetNumber<bool>("enabled");
        options.weapons = section->GetNumber("weapons", options.weapons);
        options.knives = section->GetNumber("knives", options.knives);
        options.gloves = section->GetNumber("gloves", options.gloves);
        options.agents = section->GetNumber("agents", options.agents);
        options.pins = section->GetNumber("pins", options.pins);
        options.stickers = section->GetNumber("stickers", options.stickers);
        options.patches = section->GetNumber("patches", options.patches);
        options.graffiti = section->GetNumber("graffiti", options.graffiti);
        options.music = section->GetNumber("music", options.music);
        options.storeStickers = section->GetNumber("store_stickers", options.storeStickers);
        options.statTrak = section->GetNumber("stattrak", options.statTrak);
        options.seed = std::min(section->GetNumber("seed", options.seed), 1000u);
        options.wear = std::clamp(section->GetNumber("wear", options.wear), 0.0f, 1.0f);
    }

    const KeyValue *ranks = config.GetSubkey("ranks");
    if (ranks) {
        m_competitiveRank = ranks->GetNumber("competitive_rank", m_competitiveRank);
        m_competitiveWins = ranks->GetNumber("competitive_wins", m_competitiveWins);

        m_wingmanRank = ranks->GetNumber("wingman_rank", m_wingmanRank);
        m_wingmanWins = ranks->GetNumber("wingman_wins", m_wingmanWins);

        m_dangerZoneRank = ranks->GetNumber("dangerzone_rank", m_dangerZoneRank);
        m_dangerZoneWins = ranks->GetNumber("dangerzone_wins", m_dangerZoneWins);
    }

    m_destroyUsedItems = config.GetNumber("destroy_used_items", m_destroyUsedItems);

    const KeyValue *rarityWeights = config.GetSubkey("rarity_weights");
    if (rarityWeights) {
        m_rarityWeights.clear();
        m_rarityWeights.reserve(rarityWeights->Subkeys().size());

        for (const KeyValue &subkey : rarityWeights->Subkeys()) {
            RarityWeight weight;
            weight.rarity = ToEnum<Rarity>(FromString<uint32_t>(subkey.Name()));
            weight.weight = FromString<float>(subkey.String());
            m_rarityWeights.push_back(weight);
        }
    }

    m_vacBanned = config.GetNumber("vac_banned", m_vacBanned);
    m_commendedFriendly = config.GetNumber("cmd_friendly", m_commendedFriendly);
    m_commendedTeaching = config.GetNumber("cmd_teaching", m_commendedTeaching);
    m_commendedLeader = config.GetNumber("cmd_leader", m_commendedLeader);
    m_level = config.GetNumber("player_level", m_level);
    m_xp = config.GetNumber("player_cur_xp", m_xp);

    m_country = config.GetString("country", m_country);
    m_currency = config.GetNumber("currency", m_currency);
}

float GCConfig::GetRarityWeight(Rarity rarity) const {
    for (const RarityWeight &weight : m_rarityWeights) {
        if (weight.rarity == rarity) {
            return weight.weight;
        }
    }

    return 0;
}

} // namespace gbe::csgo
