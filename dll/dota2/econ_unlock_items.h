#ifndef GBE_DOTA2_ECON_UNLOCK_ITEMS_H
#define GBE_DOTA2_ECON_UNLOCK_ITEMS_H

#include "gc_common/vpk_vdf_reader.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct GBE_DotaItemDef {
    uint32_t def_index{};
    uint8_t num_styles{};
    uint32_t locked_styles_mask{};
    bool is_sticker{};
};

struct GBE_DotaStyleUnlockInfo {
    uint32_t attr_def_index[32]{};
    bool found{false};
};

struct GBE_DotaStyleDiag {
    uint32_t multi_style_items{};
    uint32_t items_with_locked_styles{};
    std::unordered_map<std::string, uint32_t> style_field_counts;
    struct Sample {
        uint32_t def_index{};
        uint8_t num_styles{};
        std::string style1_fields;
    };
    std::vector<Sample> samples;
};

struct GBE_DotaLootListData {
    std::unordered_map<std::string, uint32_t> name_to_def;
    std::unordered_map<std::string, std::vector<std::string>> loot_lists;
    std::unordered_map<uint32_t, std::string> treasure_to_loot_list;
    std::unordered_map<uint32_t, std::string> tool_to_loot_list;
    std::unordered_map<uint32_t, std::vector<std::string>> bundle_contents;
};

struct GBE_DotaVpkData {
    std::vector<GBE_DotaItemDef> item_defs;
    GBE_DotaStyleUnlockInfo style_unlock;
    GBE_DotaStyleDiag style_diag;
    GBE_DotaLootListData loot_data;
};

// Pure schema extraction functions (unit-testable directly on parsed VDF trees).
GBE_DotaStyleUnlockInfo GBE_FindStyleUnlockAttributes(const gbe::vdf::Node &root);
std::vector<GBE_DotaItemDef> GBE_ExtractDotaItemDefs(const gbe::vdf::Node &root, GBE_DotaStyleDiag *diag = nullptr);
GBE_DotaLootListData GBE_ExtractLootListData(const gbe::vdf::Node &root);

// Discover Dota 2 pak01_dir.vpk and parse items_game.txt.
std::string GBE_FindDotaVpkPath();
GBE_DotaVpkData GBE_LoadAllDotaItemsFromVpk();

#endif // GBE_DOTA2_ECON_UNLOCK_ITEMS_H
