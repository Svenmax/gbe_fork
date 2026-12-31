// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#include "csgo_keyvalue.h"

namespace gbe::csgo {

constexpr auto SubkeyReserveCount = 8;

static bool IsSpace(char c) {
    return (c == ' ') || ((unsigned int)c - '\t' < 5);
}

class KeyValueParser {
  public:
    KeyValueParser(char *ptr, char *end) : m_ptr{ptr}, m_end{end} {}

    // skips whitespace, returns false on eof
    [[nodiscard]] bool NextToken() {
    start:
        while (true) {
            if (m_ptr == m_end) {
                return false;
            }

            if (!IsSpace(*m_ptr)) {
                break;
            }

            m_ptr++;
        }

        if (m_ptr + 1 >= m_end || m_ptr[0] != '/' || m_ptr[1] != '/') {
            return true;
        }

        m_ptr += 2;

        while (true) {
            if (m_ptr == m_end) {
                return false;
            }

            if (*m_ptr == '\n' || *m_ptr == '\r') {
                break;
            }

            m_ptr++;
        }

        goto start;
    }

    std::string_view ParseString() {
        // unquoted
        if (*m_ptr != '"') {
            char *start = m_ptr;

            while (m_ptr != m_end && !IsSpace(*m_ptr) && *m_ptr != '{' && *m_ptr != '}') {
                m_ptr++;
            }

            return {start, static_cast<size_t>(m_ptr - start)};
        }

        m_ptr++; // skip the start quote

        char *start = m_ptr;
        char *end = start;

        // escape it in place
        while (m_ptr != m_end && *m_ptr != '"') {
            if (*m_ptr == '\\' && m_end - m_ptr >= 2 && (m_ptr[1] == '"' || m_ptr[1] == '\\')) {
                m_ptr++;
            }

            *end++ = *m_ptr++;
        }

        if (m_ptr == m_end)
            m_error = true;
        else
            m_ptr++;

        return {start, static_cast<size_t>(end - start)};
    }

    bool Good() const { return !m_error; }

    char PeekCharacter() const {
        assert(m_ptr < m_end);
        return m_ptr[0];
    }

    void SkipCharacter() {
        assert(m_ptr < m_end);
        m_ptr++;
    }

  private:
    bool m_error{};
    char *m_ptr;
    char *m_end;
};

KeyValueRead::KeyValueRead(const fs::path &path, bool mergeDuplicates) {
    m_good = mergeDuplicates ? MergeToFromFile(path) : m_root.ParseFromFile(path, m_storage, 0);
}

bool KeyValueRead::MergeToFromFile(const fs::path &path) {
    std::vector<size_t> order;
    std::vector<bool> removed;
    return m_root.ParseFromFile(path, m_storage, 0) && m_root.Dedupe(order, removed);
}

KeyValue::KeyValue(std::string_view name) : m_name{name} {
}

static char *LoadFile(const fs::path &path, KeyValueStorage &storage, size_t &size) {
    FILE *f = OpenFile(path, false);
    if (!f) {
        return nullptr;
    }

    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    if (length <= 0 || length > 128 * 1024 * 1024) {
        fclose(f);
        return nullptr;
    }
    size = static_cast<size_t>(length);
    fseek(f, 0, SEEK_SET);

    char *buffer = storage.AllocateString(size);
    size_t bytesRead = fread(buffer, 1, size, f);

    fclose(f);

    if (bytesRead != size) {
        return nullptr;
    }

    return buffer;
}

bool KeyValue::ParseFromFile(const fs::path &path, KeyValueStorage &storage, unsigned depth) {
    if (depth > 64)
        return false;
    size_t fileSize;
    char *fileData = LoadFile(path, storage, fileSize);
    if (!fileData) {
        return false;
    }

    const bool bom = fileSize >= 3 && std::memcmp(fileData, "\xef\xbb\xbf", 3) == 0;
    KeyValueParser parser{fileData + (bom ? 3 : 0), fileData + fileSize};
    if (!Parse(parser, path, storage, depth + 1)) {
        return false;
    }

    return true;
}

bool KeyValue::Parse(KeyValueParser &parser, const fs::path &path, KeyValueStorage &storage, unsigned depth) {
    if (depth > 64)
        return false;
    if (!std::holds_alternative<std::vector<KeyValue>>(m_value)) {
        m_value.emplace<std::vector<KeyValue>>();
    }

    auto &subkeys = std::get<std::vector<KeyValue>>(m_value);
    subkeys.reserve(SubkeyReserveCount);

    while (true) {
        if (!parser.NextToken()) {
            return m_name.empty() && parser.Good();
        }

        if (parser.PeekCharacter() == '#') {
            if (parser.ParseString() != "#base") {
                return false;
            }

            if (!parser.NextToken() || parser.PeekCharacter() != '"') {
                return false;
            }

            auto includedPath = path.parent_path() / fs::u8path(parser.ParseString());
            if (!ParseFromFile(includedPath, storage, depth + 1)) {
                return false;
            }

            continue;
        }

        KeyValue *current;

        switch (parser.PeekCharacter()) {
        case '"':
            current = &subkeys.emplace_back(parser.ParseString());
            break;

        case '}':
            if (m_name.empty())
                return false;
            parser.SkipCharacter();
            return true;

        default:
            return false;
        }

        if (!parser.NextToken()) {
            return false;
        }

        switch (parser.PeekCharacter()) {
        case '"':
            current->m_value = parser.ParseString();
            break;

        case '{':
            parser.SkipCharacter();
            if (!current->Parse(parser, path, storage, depth + 1)) {
                return false;
            }
            break;

        default:
            return false;
        }
    }
}

bool KeyValue::Dedupe(std::vector<size_t> &order, std::vector<bool> &removed) {
    auto *children = std::get_if<std::vector<KeyValue>>(&m_value);
    if (!children) {
        return true;
    }

    auto &subkeys = *children;

    order.resize(subkeys.size());
    for (size_t i = 0; i < subkeys.size(); i++) {
        order[i] = i;
    }

    auto predicate = [&subkeys](size_t a, size_t b) {
        auto compare = subkeys[a].m_name.compare(subkeys[b].m_name);
        return compare ? (compare < 0) : (a < b);
    };

    std::sort(order.begin(), order.end(), predicate);

    removed.clear();
    removed.resize(subkeys.size(), false);
    size_t groupStart = 0;

    for (size_t i = 1; i < order.size(); i++) {
        KeyValue &current = subkeys[order[i]];
        KeyValue &existing = subkeys[order[groupStart]];

        if (existing.m_name != current.m_name) {
            groupStart = i;
            continue;
        }

        if (existing.m_value.index() != current.m_value.index()) {
            return false;
        }

        auto *dst = std::get_if<std::vector<KeyValue>>(&existing.m_value);
        if (dst) {
            auto &src = std::get<std::vector<KeyValue>>(current.m_value);
            dst->insert(dst->end(), std::make_move_iterator(src.begin()), std::make_move_iterator(src.end()));
        } else {
            existing.m_value = std::move(current.m_value);
        }

        removed[order[i]] = true;
    }

    size_t write = 0;
    for (size_t read = 0; read < subkeys.size(); read++) {
        if (removed[read]) {
            continue;
        }

        if (write != read) {
            subkeys[write] = std::move(subkeys[read]);
        }

        write++;
    }
    subkeys.resize(write);

    for (KeyValue &subkey : subkeys) {
        if (!subkey.Dedupe(order, removed)) {
            return false;
        }
    }

    return true;
}

const KeyValue *KeyValue::GetSubkey(std::string_view name) const {
    for (const KeyValue &subkey : Subkeys()) {
        if (subkey.m_name == name) {
            return &subkey;
        }
    }

    return nullptr;
}

std::string_view KeyValue::GetString(std::string_view name, std::string_view fallback) const {
    const KeyValue *subkey = GetSubkey(name);
    if (!subkey) {
        return fallback;
    }

    return subkey->String();
}

KeyValueWrite::KeyValueWrite(FILE *file) : m_file{file} {
}

void KeyValueWrite::WriteText(std::string_view text) {
    fwrite(text.data(), 1, text.size(), m_file);
}

void KeyValueWrite::WriteQuoted(std::string_view text) {
    WriteText("\"");

    std::size_t start = 0;

    for (size_t i = text.find_first_of("\"\\"); i != std::string_view::npos;
         i = text.find_first_of("\"\\", i + 1)) {
        WriteText(text.substr(start, i - start));
        WriteText("\\");
        start = i;
    }

    WriteText(text.substr(start));
    WriteText("\"");
}

void KeyValueWrite::WriteIndent() {
    for (int i = 0; i < m_depth; i++) {
        WriteText("\t");
    }
}

void KeyValueWrite::BeginBlock(std::string_view name) {
    WriteIndent();
    WriteQuoted(name);
    WriteText("\n");
    WriteIndent();
    WriteText("{\n");
    m_depth++;
}

void KeyValueWrite::AddString(std::string_view name, std::string_view value) {
    WriteIndent();
    WriteQuoted(name);
    WriteText("\t\t");
    WriteQuoted(value);
    WriteText("\n");
}

void KeyValueWrite::EndBlock() {
    m_depth--;
    WriteIndent();
    WriteText("}\n");
}

} // namespace gbe::csgo
