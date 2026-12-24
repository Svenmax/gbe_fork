#include "dota2/econ_unlock_items.h"
#include "diag/gbe_diag_log.h"

#include <cstdlib>
#include <filesystem>
#include <unordered_set>

extern std::string get_full_program_path();

namespace {

bool IsCosmeticPrefab(const std::string &prefab) {
    static const std::unordered_set<std::string> kCosmeticPrefabs = {
        "wearable", "courier", "ward", "loading_screen", "taunt",
        "terrain", "hero_effigy_block", "announcer", "announcer_pack",
        "music", "pennant", "cursor_pack",
        "weather", "emoticon", "spray", "emblem",
        "hero_statue",
        "creep", "creep_skin",
        "tower", "tower_skin",
        "radiantcreeps", "direcreeps",
        "radianttowers", "diretowers",
        "radiantsiegecreeps", "diresiegecreeps",
        "hud_skin",
        "kill_effect", "kill_streak_effect",
        "blink_effect", "teleport_effect", "tp_effect",
        "versus_screen",
        "map_effect",
        "courier_effect",
        "roshan", "tormentor", "ancient",
        "sticker", "sticker_capsule", "socket_gem",
        "emoticon_tool", "bundle", "tool",
        "treasure_chest", "retired_treasure_chest", "key",
        "streak_effect", "dynamic_recipe",
        "courier_wearable", "showcase_decoration",
        "default_item",
        "summons", "head_effect", "death_effect",
        "misc",
    };

    static const std::unordered_set<std::string> kExcludedPrefabs = {
        "recipe",
        "tournament", "player_card", "retired_item",
        "ticket", "league", "passport", "gem",
        "supply_crate",
    };

    size_t start = 0;
    bool has_excluded = false;
    bool has_cosmetic = false;
    while (start < prefab.size()) {
        size_t end = prefab.find(' ', start);
        if (end == std::string::npos) end = prefab.size();
        const std::string token = prefab.substr(start, end - start);
        if (kExcludedPrefabs.count(token)) has_excluded = true;
        if (kCosmeticPrefabs.count(token)) has_cosmetic = true;
        start = end + 1;
    }
    if (has_excluded) return false;
    return has_cosmetic;
}

const gbe::vdf::Node *FindItemsGameRoot(const gbe::vdf::Node &root) noexcept {
    if (const gbe::vdf::Node *ig = root.find("items_game"))
        return ig;
    for (const auto &c : root.children) {
        if (c.key == "items_game")
            return &c;
    }
    return nullptr;
}

} // namespace

GBE_DotaStyleUnlockInfo GBE_FindStyleUnlockAttributes(const gbe::vdf::Node &root) {
    GBE_DotaStyleUnlockInfo info{};
    const gbe::vdf::Node *items_game = FindItemsGameRoot(root);
    if (!items_game) return info;

    const gbe::vdf::Node *attributes = items_game->find("attributes");
    if (!attributes) return info;

    for (const auto &attr_node : attributes->children) {
        const std::string attr_name = attr_node.get_string("name");
        uint32_t attr_id = 0;
        try {
            attr_id = static_cast<uint32_t>(std::stoul(attr_node.key));
        } catch (...) {
            continue;
        }
        if (attr_id == 0) continue;

        if (attr_name.rfind("unlock_style_", 0) == 0) {
            try {
                const uint32_t style_idx = static_cast<uint32_t>(std::stoul(attr_name.substr(13)));
                if (style_idx > 0 && style_idx < 32) {
                    info.attr_def_index[style_idx] = attr_id;
                    info.found = true;
                }
            } catch (...) {}
        } else if (attr_name.rfind("style_", 0) == 0 && attr_name.find("_unlock") != std::string::npos) {
            const size_t num_start = 6;
            const size_t num_end = attr_name.find('_', num_start);
            if (num_end != std::string::npos) {
                try {
                    const uint32_t style_idx = static_cast<uint32_t>(std::stoul(attr_name.substr(num_start, num_end - num_start)));
                    if (style_idx > 0 && style_idx < 32) {
                        info.attr_def_index[style_idx] = attr_id;
                        info.found = true;
                    }
                } catch (...) {}
            }
        }
    }

    return info;
}

std::vector<GBE_DotaItemDef> GBE_ExtractDotaItemDefs(const gbe::vdf::Node &root, GBE_DotaStyleDiag *diag) {
    std::vector<GBE_DotaItemDef> result;
    const gbe::vdf::Node *items_game = FindItemsGameRoot(root);
    if (!items_game) return result;

    const gbe::vdf::Node *items = items_game->find("items");
    if (!items) return result;

    const gbe::vdf::Node *prefabs_node = items_game->find("prefabs");
    std::unordered_map<std::string, std::string> prefab_inherits;
    if (prefabs_node) {
        for (const auto &p : prefabs_node->children) {
            prefab_inherits[p.key] = p.get_string("prefab");
        }
    }

    auto resolve_prefab = [&](const std::string &prefab) -> bool {
        if (IsCosmeticPrefab(prefab)) return true;
        std::string current = prefab;
        for (int depth = 0; depth < 3; ++depth) {
            auto it = prefab_inherits.find(current);
            if (it == prefab_inherits.end()) break;
            if (IsCosmeticPrefab(it->second)) return true;
            current = it->second;
        }
        return false;
    };

    uint32_t multi_style_items = 0;
    uint32_t items_with_locked_styles = 0;
    std::unordered_map<std::string, uint32_t> style_field_counts;

    static const std::unordered_set<std::string> kLoadoutBlacklist = {
        "recipe", "tournament", "player_card", "retired_item",
        "ticket", "league", "passport", "gem", "supply_crate",
    };

    for (const auto &item_node : items->children) {
        uint32_t def_index = 0;
        try {
            def_index = static_cast<uint32_t>(std::stoul(item_node.key));
        } catch (...) {
            continue;
        }
        if (def_index == 0) continue;

        const std::string prefab = item_node.get_string("prefab");
        if (prefab.empty()) continue;

        const bool has_player_loadout = (item_node.get_string("player_loadout") == "1");
        if (!resolve_prefab(prefab) && !has_player_loadout)
            continue;

        if (has_player_loadout) {
            bool blacklisted = false;
            size_t s = 0;
            while (s < prefab.size()) {
                size_t e = prefab.find(' ', s);
                if (e == std::string::npos) e = prefab.size();
                if (kLoadoutBlacklist.count(prefab.substr(s, e - s))) {
                    blacklisted = true;
                    break;
                }
                s = e + 1;
            }
            if (blacklisted) continue;
        }

        uint8_t num_styles = 0;
        uint32_t locked_styles_mask = 0;
        if (const gbe::vdf::Node *styles_node = item_node.find("styles")) {
            num_styles = static_cast<uint8_t>(styles_node->children.size());
            if (num_styles > 1) {
                ++multi_style_items;
                for (uint8_t si = 0; si < num_styles && si < 32; ++si) {
                    const auto &style_node = styles_node->children[si];
                    const gbe::vdf::Node *unlock_node = style_node.find("unlock");
                    if (unlock_node && !unlock_node->children.empty()) {
                        locked_styles_mask |= (1u << si);
                    }
                    for (const auto &child : style_node.children) {
                        style_field_counts[child.key]++;
                    }
                }
                if (diag && diag->samples.size() < 5) {
                    GBE_DotaStyleDiag::Sample sample;
                    sample.def_index = def_index;
                    sample.num_styles = num_styles;
                    if (styles_node->children.size() > 1) {
                        for (const auto &sc : styles_node->children[1].children) {
                            sample.style1_fields += sc.key + "=" + sc.value + " ";
                        }
                    }
                    diag->samples.push_back(std::move(sample));
                }
            }
        }

        if (locked_styles_mask != 0)
            ++items_with_locked_styles;

        const bool is_sticker = (prefab.find("sticker") != std::string::npos &&
                                 prefab.find("sticker_capsule") == std::string::npos);

        result.push_back({def_index, num_styles, locked_styles_mask, is_sticker});
    }

    if (diag) {
        diag->multi_style_items = multi_style_items;
        diag->items_with_locked_styles = items_with_locked_styles;
        diag->style_field_counts = std::move(style_field_counts);
    }

    return result;
}

GBE_DotaLootListData GBE_ExtractLootListData(const gbe::vdf::Node &root) {
    GBE_DotaLootListData data;
    const gbe::vdf::Node *items_game = FindItemsGameRoot(root);
    if (!items_game) return data;

    if (const gbe::vdf::Node *items_node = items_game->find("items")) {
        for (const auto &item : items_node->children) {
            uint32_t def_index = 0;
            try { def_index = static_cast<uint32_t>(std::stoul(item.key)); } catch (...) { continue; }
            if (def_index == 0) continue;

            const std::string name = item.get_string("name");
            if (!name.empty()) {
                data.name_to_def[name] = def_index;
            }

            if (const gbe::vdf::Node *static_attrs = item.find("static_attributes")) {
                const std::string ll = static_attrs->get_string("treasure loot list");
                if (!ll.empty()) data.treasure_to_loot_list[def_index] = ll;
            }

            if (const gbe::vdf::Node *bundle_node = item.find("bundle")) {
                std::vector<std::string> contents;
                for (const auto &entry : bundle_node->children) {
                    if (!entry.key.empty()) contents.push_back(entry.key);
                }
                if (!contents.empty()) data.bundle_contents[def_index] = std::move(contents);
            }

            if (const gbe::vdf::Node *tool_node = item.find("tool")) {
                if (const gbe::vdf::Node *usage_node = tool_node->find("usage")) {
                    const std::string tool_ll = usage_node->get_string("loot_list");
                    if (!tool_ll.empty()) data.tool_to_loot_list[def_index] = tool_ll;
                }
            }
        }
    }

    if (const gbe::vdf::Node *loot_lists_node = items_game->find("loot_lists")) {
        for (const auto &ll : loot_lists_node->children) {
            std::vector<std::string> entries;
            for (const auto &entry : ll.children) {
                if (entry.children.empty() && !entry.key.empty()) {
                    entries.push_back(entry.key);
                }
            }
            if (!entries.empty()) data.loot_lists[ll.key] = std::move(entries);
        }
    }

    return data;
}

std::string GBE_FindDotaVpkPath() {
    static const char *const kRelCandidates[] = {
        "../../dota/pak01_dir.vpk",
        "../dota/pak01_dir.vpk",
        "dota/pak01_dir.vpk",
        "../game/dota/pak01_dir.vpk",
        "pak01_dir.vpk",
    };

    for (const char *c : kRelCandidates) {
        std::error_code ec;
        if (std::filesystem::exists(c, ec)) {
            return std::filesystem::absolute(c, ec).string();
        }
    }

    const std::string prog_path = get_full_program_path();
    const std::vector<std::string> prog_candidates = {
        prog_path + "../../dota/pak01_dir.vpk",
        prog_path + "../../../dota/pak01_dir.vpk",
        prog_path + "../../../../game/dota/pak01_dir.vpk",
    };

    for (const auto &c : prog_candidates) {
        std::error_code ec;
        auto p = std::filesystem::absolute(c, ec);
        if (!ec && std::filesystem::exists(p, ec)) {
            return p.string();
        }
    }

    return "";
}

GBE_DotaVpkData GBE_LoadAllDotaItemsFromVpk() {
    std::string vpk_path = GBE_FindDotaVpkPath();
    if (vpk_path.empty()) {
        if (const char *env = std::getenv("GBE_DOTA_VPK_PATH"); env && env[0]) {
            vpk_path = env;
        }
    }
    if (vpk_path.empty()) {
        GBE_DIAG_DEBUG("DOTA_VPK", "Dota 2 pak01_dir.vpk not found; skipping VPK item extraction");
        return {};
    }

    std::string items_game_text;
    if (!gbe::vpk::ExtractFileFromVpk(vpk_path, "txt", "scripts/items", "items_game", items_game_text)) {
        if (!gbe::vpk::ExtractFileFromVpk(vpk_path, "txt", "scripts/npc", "items_game", items_game_text)) {
            GBE_DIAG_WARN("DOTA_VPK", "Failed extracting items_game.txt from %s", vpk_path.c_str());
            return {};
        }
    }
    if (items_game_text.empty())
        return {};

    gbe::vdf::Node root;
    if (!gbe::vdf::ParseText(items_game_text, root)) {
        GBE_DIAG_WARN("DOTA_VPK", "Failed parsing VDF items_game.txt (%zu bytes)", items_game_text.size());
        return {};
    }

    GBE_DotaVpkData data;
    data.item_defs = GBE_ExtractDotaItemDefs(root, &data.style_diag);
    data.style_unlock = GBE_FindStyleUnlockAttributes(root);
    data.loot_data = GBE_ExtractLootListData(root);
    GBE_DIAG_INFO("DOTA_VPK", "Loaded %zu cosmetic defs, %zu loot lists from %s",
                  data.item_defs.size(), data.loot_data.loot_lists.size(), vpk_path.c_str());
    return data;
}
