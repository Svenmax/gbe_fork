#ifndef GBE_VPK_VDF_READER_H
#define GBE_VPK_VDF_READER_H

#include <cstdint>
#include <string>
#include <vector>

namespace gbe {
namespace vpk {

// Extract a single file from a Valve VPK v1/v2 directory archive (<name>_dir.vpk + <name>_NNN.vpk).
// Shared across Source / Source 2 games (Dota 2 570, CS:GO/CS2 730, TF2 440).
bool ExtractFileFromVpk(
    const std::string &vpk_dir_path,
    const std::string &target_extension,
    const std::string &target_path,
    const std::string &target_filename,
    std::string &out_data);

} // namespace vpk

namespace vdf {

struct Node {
    std::string key;
    std::string value;
    std::vector<Node> children;

    const Node *find(const std::string &k) const noexcept;
    std::string get_string(const std::string &k, const std::string &def = "") const;
};

// Parse Valve KeyValues (VDF) text (e.g., items_game.txt) into a DOM tree.
bool ParseText(const std::string &text, Node &out_root);

} // namespace vdf
} // namespace gbe

#endif // GBE_VPK_VDF_READER_H
