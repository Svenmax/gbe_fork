#include "gc_common/vpk_vdf_reader.h"

#include <cstdio>
#include <fstream>
#include <utility>

namespace gbe {
namespace vpk {

namespace {

struct VpkDirectoryEntry {
    uint32_t crc{};
    uint16_t preload_bytes{};
    uint16_t archive_index{};
    uint32_t entry_offset{};
    uint32_t entry_length{};
};

} // namespace

bool ExtractFileFromVpk(
    const std::string &vpk_dir_path,
    const std::string &target_extension,
    const std::string &target_path,
    const std::string &target_filename,
    std::string &out_data) {
    std::ifstream f(vpk_dir_path, std::ios::binary);
    if (!f.is_open())
        return false;

    uint32_t signature = 0, version = 0, tree_size = 0;
    f.read(reinterpret_cast<char *>(&signature), 4);
    f.read(reinterpret_cast<char *>(&version), 4);
    f.read(reinterpret_cast<char *>(&tree_size), 4);

    if (!f.good() || signature != 0x55AA1234u || (version != 1u && version != 2u))
        return false;

    if (version == 2u) {
        uint32_t extra[4]{};
        f.read(reinterpret_cast<char *>(extra), sizeof(extra));
        if (!f.good())
            return false;
    }

    const std::streampos tree_start = f.tellg();
    const std::streampos tree_end = tree_start + static_cast<std::streamoff>(tree_size);

    auto read_null_string = [&](std::string &s) -> bool {
        s.clear();
        char c = '\0';
        while (f.get(c)) {
            if (c == '\0')
                return true;
            s += c;
        }
        return false;
    };

    std::string ext, path, filename;
    while (true) {
        if (!read_null_string(ext)) return false;
        if (ext.empty()) break;

        while (true) {
            if (!read_null_string(path)) return false;
            if (path.empty()) break;

            while (true) {
                if (!read_null_string(filename)) return false;
                if (filename.empty()) break;

                VpkDirectoryEntry entry{};
                f.read(reinterpret_cast<char *>(&entry.crc), 4);
                f.read(reinterpret_cast<char *>(&entry.preload_bytes), 2);
                f.read(reinterpret_cast<char *>(&entry.archive_index), 2);
                f.read(reinterpret_cast<char *>(&entry.entry_offset), 4);
                f.read(reinterpret_cast<char *>(&entry.entry_length), 4);

                uint16_t terminator = 0;
                f.read(reinterpret_cast<char *>(&terminator), 2);
                if (!f.good())
                    return false;

                std::string preload_data;
                if (entry.preload_bytes > 0) {
                    preload_data.resize(entry.preload_bytes);
                    f.read(preload_data.data(), entry.preload_bytes);
                    if (!f.good())
                        return false;
                }

                if (ext == target_extension && path == target_path && filename == target_filename) {
                    out_data = std::move(preload_data);
                    if (entry.entry_length > 0) {
                        std::string archive_data(entry.entry_length, '\0');
                        if (entry.archive_index == 0x7FFFu) {
                            const std::streampos data_pos = tree_end + static_cast<std::streamoff>(entry.entry_offset);
                            f.seekg(data_pos);
                            f.read(archive_data.data(), entry.entry_length);
                            if (!f.good())
                                return false;
                        } else {
                            const size_t dir_pos = vpk_dir_path.rfind("_dir.vpk");
                            if (dir_pos == std::string::npos)
                                return false;
                            char archive_suffix[16];
                            std::snprintf(archive_suffix, sizeof(archive_suffix), "_%03u.vpk", entry.archive_index);
                            const std::string archive_path = vpk_dir_path.substr(0, dir_pos) + archive_suffix;

                            std::ifstream af(archive_path, std::ios::binary);
                            if (!af.is_open())
                                return false;
                            af.seekg(entry.entry_offset);
                            af.read(archive_data.data(), entry.entry_length);
                            if (!af.good())
                                return false;
                        }
                        out_data += archive_data;
                    }
                    return true;
                }
            }
        }
    }

    return false;
}

} // namespace vpk

namespace vdf {

const Node *Node::find(const std::string &k) const noexcept {
    for (const auto &c : children) {
        if (c.key == k)
            return &c;
    }
    return nullptr;
}

std::string Node::get_string(const std::string &k, const std::string &def) const {
    const Node *n = find(k);
    if (n && n->children.empty())
        return n->value;
    return def;
}

namespace {

void SkipWhitespaceAndComments(const std::string &text, size_t &pos) noexcept {
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++pos;
        } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '/') {
            pos += 2;
            while (pos < text.size() && text[pos] != '\n')
                ++pos;
        } else {
            break;
        }
    }
}

bool ParseQuotedString(const std::string &text, size_t &pos, std::string &out) {
    if (pos >= text.size() || text[pos] != '"')
        return false;
    ++pos;
    out.clear();
    while (pos < text.size()) {
        char c = text[pos];
        if (c == '"') {
            ++pos;
            return true;
        }
        if (c == '\\' && pos + 1 < text.size()) {
            ++pos;
            c = text[pos];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case '\\': out += '\\'; break;
                case '"': out += '"'; break;
                default: out += '\\'; out += c; break;
            }
        } else {
            out += c;
        }
        ++pos;
    }
    return false;
}

bool ParseUnquotedString(const std::string &text, size_t &pos, std::string &out) {
    out.clear();
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '{' || c == '}' || c == '"')
            break;
        out += c;
        ++pos;
    }
    return !out.empty();
}

bool ParseString(const std::string &text, size_t &pos, std::string &out) {
    SkipWhitespaceAndComments(text, pos);
    if (pos >= text.size())
        return false;
    if (text[pos] == '"')
        return ParseQuotedString(text, pos, out);
    return ParseUnquotedString(text, pos, out);
}

bool ParseNode(const std::string &text, size_t &pos, Node &node) {
    if (!ParseString(text, pos, node.key))
        return false;
    SkipWhitespaceAndComments(text, pos);
    if (pos >= text.size())
        return false;

    if (text[pos] == '{') {
        ++pos;
        while (true) {
            SkipWhitespaceAndComments(text, pos);
            if (pos >= text.size())
                return false;
            if (text[pos] == '}') {
                ++pos;
                return true;
            }
            Node child;
            if (!ParseNode(text, pos, child))
                return false;
            node.children.push_back(std::move(child));
        }
    }

    return ParseString(text, pos, node.value);
}

} // namespace

bool ParseText(const std::string &text, Node &out_root) {
    size_t pos = 0;
    out_root.key = "root";
    out_root.value.clear();
    out_root.children.clear();
    while (pos < text.size()) {
        SkipWhitespaceAndComments(text, pos);
        if (pos >= text.size())
            break;
        Node child;
        if (!ParseNode(text, pos, child))
            return false;
        out_root.children.push_back(std::move(child));
    }
    return true;
}

} // namespace vdf
} // namespace gbe
