// Adapted from csgo_gc (c) 2024-2026 Mikko Kokko and Theeto. See LICENSE.
#pragma once
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace gbe::csgo {
namespace fs = std::filesystem;

template <typename E> constexpr auto FromEnum(E value) {
    return static_cast<std::underlying_type_t<E>>(value);
}

template <typename E> constexpr E ToEnum(std::underlying_type_t<E> value) {
    return static_cast<E>(value);
}

template <class... T> struct Visitor : T... {
    using T::operator()...;
};
template <class... T> Visitor(T...) -> Visitor<T...>;

template <class T, class Predicate> bool EraseIf(std::vector<T> &items, Predicate predicate) {
    auto it = std::remove_if(items.begin(), items.end(), predicate);
    if (it == items.end())
        return false;
    items.erase(it, items.end());
    return true;
}

template <class T> using StringMap = std::unordered_map<std::string, T>;

struct NonCopyable {
    NonCopyable() = default;
    NonCopyable(const NonCopyable &) = delete;
    NonCopyable &operator=(const NonCopyable &) = delete;
};

inline uint32_t FloatToUint32(float value) noexcept {
    if (!(value >= 0.0f) || value >= 4294967296.0f)
        return 0;
    return static_cast<uint32_t>(value);
}

inline FILE *OpenFile(const fs::path &file, bool write) {
#ifdef _WIN32
    return _wfopen(file.c_str(), write ? L"wb" : L"rb");
#else
    return std::fopen(file.c_str(), write ? "wb" : "rb");
#endif
}
} // namespace gbe::csgo
