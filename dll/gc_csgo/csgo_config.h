// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include "csgo_constants.h"
#include "csgo_item_schema_const.h"

namespace gbe::csgo {

struct RarityWeight {
    Rarity rarity;
    float weight;
};

struct AutoInventoryConfig {
    bool enabled{};
    bool weapons{true}, knives{true}, gloves{true}, agents{true}, pins{true};
    bool stickers{true}, patches{true}, graffiti{true}, music{true};
    bool storeStickers{true};
    bool statTrak{};
    uint32_t seed{41};
    float wear{0.000001f};
};

class GCConfig {
  public:
    explicit GCConfig(const fs::path &directory);
    float GetRarityWeight(Rarity rarity) const;
    fs::path m_itemSchemaPath;
    fs::path m_extraSchemaPath;
    fs::path m_initialInventory;
    AutoInventoryConfig m_autoInventory;

    RankId m_competitiveRank{RankNone};
    int m_competitiveWins{0};
    RankId m_wingmanRank{RankNone};
    int m_wingmanWins{0};
    DangerZoneRankId m_dangerZoneRank{DangerZoneRankNone};
    int m_dangerZoneWins{0};

    bool m_destroyUsedItems{true};

    bool m_vacBanned{false};
    int m_commendedFriendly{0};
    int m_commendedTeaching{0};
    int m_commendedLeader{0};
    int m_level{0};
    int m_xp{0};

    std::string m_country{"FI"};
    int m_currency{2};

  private:
    // default to valve weights
    std::vector<RarityWeight> m_rarityWeights{
        {Rarity::Common, 10000000}, {Rarity::Uncommon, 2000000}, {Rarity::Rare, 400000},
        {Rarity::Mythical, 80000},  {Rarity::Legendary, 16000},  {Rarity::Ancient, 3200},
        {Rarity::Unusual, 1280},
    };
};

} // namespace gbe::csgo
