// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include "csgo_common.h"
#include <cmath>

namespace gbe::csgo {

class KeyValueParser;
class KeyValueStorage;

template <typename T> inline T FromString(std::string_view string) {
    if (string.empty())
        return T{};
    T value{};
    const char *begin = string.data();
    const char *end = string.data() + string.size();
    std::from_chars_result result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return 0;
    }

    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value))
            return T{};
    }
    return value;
}

template <typename T> inline bool FromString(std::string_view string, T &value) {
    if (string.empty())
        return false;
    const char *begin = string.data();
    const char *end = string.data() + string.size();
    std::from_chars_result result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }

    return true;
}

#if defined(__APPLE__)
// can't do from_chars with floats on macos...
template <> inline float FromString(std::string_view string) {
    std::string temp{string}; // should fit the short string buffer
    return strtof(temp.c_str(), nullptr);
}
#endif

template <> inline bool FromString(std::string_view string) {
    return FromString<int>(string) ? true : false;
}

class KeyValue {
  public:
    KeyValue() = default;
    KeyValue(std::string_view name);

    std::string_view Name() const { return m_name; }

    std::string_view String() const {
        const auto *result = std::get_if<std::string_view>(&m_value);
        return result ? *result : std::string_view{};
    }

    const std::vector<KeyValue> &Subkeys() const {
        const auto *result = std::get_if<std::vector<KeyValue>>(&m_value);
        static const std::vector<KeyValue> empty;
        return result ? *result : empty;
    }

    // parsing helpers
    const KeyValue *GetSubkey(std::string_view name) const;
    std::string_view GetString(std::string_view name, std::string_view fallback = {}) const;

    // template helpers for parsing/writing integers/floats

    template <typename T> T GetNumber(std::string_view name, T fallback = 0) const {
        const KeyValue *subkey = GetSubkey(name);
        if (!subkey) {
            return fallback;
        }

        if constexpr (std::is_enum<T>::value) {
            return static_cast<T>(FromString<typename std::underlying_type<T>::type>(subkey->String()));
        } else {
            return FromString<T>(subkey->String());
        }
    }

  private:
    friend class KeyValueRead;

    bool ParseFromFile(const fs::path &path, KeyValueStorage &storage, unsigned depth);
    bool Parse(KeyValueParser &parser, const fs::path &path, KeyValueStorage &storage, unsigned depth);
    bool Dedupe(std::vector<size_t> &order, std::vector<bool> &removed);

    std::string_view m_name;
    std::variant<std::vector<KeyValue>, std::string_view> m_value;
};

class KeyValueStorage {
  public:
    char *AllocateString(size_t length) { return m_strings.emplace_back(std::make_unique<char[]>(length)).get(); }

  private:
    std::vector<std::unique_ptr<char[]>> m_strings;
};

class KeyValueRead : public NonCopyable {
  public:
    explicit KeyValueRead(const fs::path &path, bool mergeDuplicates = true);

    bool Good() const { return m_good; }
    const KeyValue &Root() const { return m_root; }

    bool MergeToFromFile(const fs::path &path);

  private:
    KeyValueStorage m_storage;
    KeyValue m_root;
    bool m_good{};
};

class KeyValueWrite {
  public:
    KeyValueWrite(FILE *file);

    void BeginBlock(std::string_view name);
    void AddString(std::string_view name, std::string_view value);
    void EndBlock();

    template <typename T> void AddNumber(std::string_view name, T value) {
        AddString(name, std::to_string(value));
    }

  private:
    void WriteText(std::string_view text);
    void WriteQuoted(std::string_view text);
    void WriteIndent();

    FILE *m_file{};
    int m_depth{};
};

} // namespace gbe::csgo
