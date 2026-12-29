#include "gc_common/vpk_vdf_reader.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <new>
#include <utility>

namespace gbe {
namespace vpk {

namespace {

constexpr uint32_t kVpkSignature       = 0x55AA1234u;
constexpr uint16_t kVpkEntryTerminator = 0xFFFFu;
constexpr uint32_t kMaxVpkTreeSize     = 64u * 1024u * 1024u;
constexpr uint32_t kMaxVpkEntryLength  = 256u * 1024u * 1024u;
constexpr size_t   kMaxVpkStringLength = 1024u;

struct VpkDirectoryEntry {
    uint32_t crc{};
    uint16_t preload_bytes{};
    uint16_t archive_index{};
    uint32_t entry_offset{};
    uint32_t entry_length{};
};

bool StreamHasBytesAt(std::ifstream &stream, uint64_t offset, uint64_t length) {
    stream.seekg(0, std::ios::end);
    const std::streampos end_pos = stream.tellg();
    if (!stream.good() || end_pos < 0)
        return false;
    const uint64_t file_size = static_cast<uint64_t>(end_pos);
    return offset <= file_size && length <= (file_size - offset);
}

} // namespace

bool ExtractFileFromVpk(
    const std::string &vpk_dir_path,
    const std::string &target_extension,
    const std::string &target_path,
    const std::string &target_filename,
    std::string &out_data) {
    out_data.clear();
    try {
        std::ifstream f(vpk_dir_path, std::ios::binary);
        if (!f.is_open())
            return false;

        uint32_t signature = 0, version = 0, tree_size = 0;
        f.read(reinterpret_cast<char *>(&signature), 4);
        f.read(reinterpret_cast<char *>(&version), 4);
        f.read(reinterpret_cast<char *>(&tree_size), 4);

        if (!f.good() || signature != kVpkSignature || (version != 1u && version != 2u))
            return false;
        if (tree_size == 0u || tree_size > kMaxVpkTreeSize)
            return false;

        if (version == 2u) {
            uint32_t extra[4]{};
            f.read(reinterpret_cast<char *>(extra), sizeof(extra));
            if (!f.good())
                return false;
        }

        const std::streampos tree_start_pos = f.tellg();
        if (tree_start_pos < 0)
            return false;
        const uint64_t tree_start = static_cast<uint64_t>(tree_start_pos);
        const uint64_t tree_end = tree_start + static_cast<uint64_t>(tree_size);

        if (!StreamHasBytesAt(f, tree_start, tree_size))
            return false;
        f.seekg(static_cast<std::streamoff>(tree_start), std::ios::beg);

        std::string tree_buf(tree_size, '\0');
        f.read(tree_buf.data(), static_cast<std::streamsize>(tree_size));
        if (!f.good())
            return false;

        size_t pos = 0;
        auto read_null_string = [&](std::string &s) -> bool {
            s.clear();
            const size_t start = pos;
            while (pos < tree_buf.size()) {
                const char c = tree_buf[pos++];
                if (c == '\0') {
                    s.assign(tree_buf.data() + start, (pos - 1u) - start);
                    return true;
                }
                if ((pos - start) > kMaxVpkStringLength)
                    return false;
            }
            return false;
        };

        auto read_bytes = [&](void *dst, size_t n) noexcept -> bool {
            if (tree_buf.size() - pos < n)
                return false;
            std::memcpy(dst, tree_buf.data() + pos, n);
            pos += n;
            return true;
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
                    uint16_t terminator = 0;
                    if (!read_bytes(&entry.crc, 4) ||
                        !read_bytes(&entry.preload_bytes, 2) ||
                        !read_bytes(&entry.archive_index, 2) ||
                        !read_bytes(&entry.entry_offset, 4) ||
                        !read_bytes(&entry.entry_length, 4) ||
                        !read_bytes(&terminator, 2)) {
                        return false;
                    }
                    if (terminator != kVpkEntryTerminator)
                        return false;
                    if (tree_buf.size() - pos < entry.preload_bytes)
                        return false;

                    const char *preload_ptr = tree_buf.data() + pos;
                    pos += entry.preload_bytes;

                    if (ext == target_extension && path == target_path && filename == target_filename) {
                        if (entry.entry_length > kMaxVpkEntryLength)
                            return false;

                        const size_t total_size = static_cast<size_t>(entry.preload_bytes) + static_cast<size_t>(entry.entry_length);
                        out_data.resize(total_size);
                        if (entry.preload_bytes > 0u) {
                            std::memcpy(out_data.data(), preload_ptr, entry.preload_bytes);
                        }

                        if (entry.entry_length > 0u) {
                            char *archive_dst = out_data.data() + entry.preload_bytes;
                            if (entry.archive_index == 0x7FFFu) {
                                const uint64_t data_pos = tree_end + static_cast<uint64_t>(entry.entry_offset);
                                if (!StreamHasBytesAt(f, data_pos, entry.entry_length)) {
                                    out_data.clear();
                                    return false;
                                }
                                f.seekg(static_cast<std::streamoff>(data_pos), std::ios::beg);
                                f.read(archive_dst, static_cast<std::streamsize>(entry.entry_length));
                                if (!f.good()) {
                                    out_data.clear();
                                    return false;
                                }
                            } else {
                                const size_t dir_pos = vpk_dir_path.rfind("_dir.vpk");
                                if (dir_pos == std::string::npos) {
                                    out_data.clear();
                                    return false;
                                }
                                char archive_suffix[16];
                                std::snprintf(archive_suffix, sizeof(archive_suffix), "_%03u.vpk", entry.archive_index);
                                const std::string archive_path = vpk_dir_path.substr(0, dir_pos) + archive_suffix;

                                std::ifstream af(archive_path, std::ios::binary);
                                if (!af.is_open() || !StreamHasBytesAt(af, entry.entry_offset, entry.entry_length)) {
                                    out_data.clear();
                                    return false;
                                }
                                af.seekg(static_cast<std::streamoff>(entry.entry_offset), std::ios::beg);
                                af.read(archive_dst, static_cast<std::streamsize>(entry.entry_length));
                                if (!af.good()) {
                                    out_data.clear();
                                    return false;
                                }
                            }
                        }
                        return true;
                    }
                }
            }
        }
    } catch (const std::bad_alloc &) {
        out_data.clear();
        return false;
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

constexpr size_t kMaxVdfRecursionDepth = 64u;

bool SkipWhitespaceAndComments(const std::string &text, size_t &pos) noexcept {
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++pos;
        } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '/') {
            pos += 2;
            while (pos < text.size() && text[pos] != '\n')
                ++pos;
        } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '*') {
            pos += 2;
            bool closed = false;
            while (pos + 1 < text.size()) {
                if (text[pos] == '*' && text[pos + 1] == '/') {
                    pos += 2;
                    closed = true;
                    break;
                }
                ++pos;
            }
            if (!closed)
                return false;
        } else {
            break;
        }
    }
    return true;
}

// Skips optional Valve KeyValues conditional tags such as [$WIN32] or [!$LINUX].
bool SkipOptionalConditionTag(const std::string &text, size_t &pos) noexcept {
    if (!SkipWhitespaceAndComments(text, pos))
        return false;
    if (pos < text.size() && text[pos] == '[') {
        ++pos;
        while (pos < text.size() && text[pos] != ']' && text[pos] != '\n')
            ++pos;
        if (pos >= text.size() || text[pos] != ']')
            return false;
        ++pos;
    }
    return true;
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
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '{' || c == '}' || c == '"' || c == '[' || c == ']')
            break;
        out += c;
        ++pos;
    }
    return !out.empty();
}

bool ParseString(const std::string &text, size_t &pos, std::string &out) {
    if (!SkipWhitespaceAndComments(text, pos) || pos >= text.size())
        return false;
    if (text[pos] == '"')
        return ParseQuotedString(text, pos, out);
    return ParseUnquotedString(text, pos, out);
}

bool ParseNode(const std::string &text, size_t &pos, Node &node, size_t depth) {
    if (depth > kMaxVdfRecursionDepth)
        return false;
    if (!ParseString(text, pos, node.key))
        return false;
    if (!SkipOptionalConditionTag(text, pos) || !SkipWhitespaceAndComments(text, pos))
        return false;
    if (pos >= text.size())
        return false;

    if (text[pos] == '{') {
        ++pos;
        while (true) {
            if (!SkipWhitespaceAndComments(text, pos) || pos >= text.size())
                return false;
            if (text[pos] == '}') {
                ++pos;
                return true;
            }
            Node child;
            if (!ParseNode(text, pos, child, depth + 1u))
                return false;
            node.children.push_back(std::move(child));
        }
    }

    if (!ParseString(text, pos, node.value))
        return false;
    return SkipOptionalConditionTag(text, pos);
}

} // namespace

bool ParseText(const std::string &text, Node &out_root) {
    size_t pos = 0;
    out_root.key = "root";
    out_root.value.clear();
    out_root.children.clear();
    while (pos < text.size()) {
        if (!SkipWhitespaceAndComments(text, pos))
            return false;
        if (pos >= text.size())
            break;
        Node child;
        if (!ParseNode(text, pos, child, 0u))
            return false;
        out_root.children.push_back(std::move(child));
    }
    return true;
}

} // namespace vdf
} // namespace gbe
