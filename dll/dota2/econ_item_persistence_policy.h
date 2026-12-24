#ifndef GBE_ECON_ITEM_PERSISTENCE_POLICY_H
#define GBE_ECON_ITEM_PERSISTENCE_POLICY_H

#include <cstdint>

namespace gbe {
namespace econ {

inline constexpr bool IsDotaVpkAutoLocalItemId(uint64_t local_id) noexcept
{
    return local_id >= 0x40000001ull && local_id <= 0x5FFFFFFFull;
}

template <typename ItemT>
inline bool HasUserItemCustomizations(const ItemT &item) noexcept
{
    if (!item.equip_states.empty())
        return true;
    if (item.style != 0)
        return true;
    if (!item.custom_name.empty() || !item.custom_desc.empty())
        return true;
    for (const auto &attr : item.attributes) {
        if (attr.def != 400u)
            return true;
    }
    return false;
}

template <typename ItemT>
inline bool ShouldPersistEconItem(const ItemT &item) noexcept
{
    if (!item.vpk_auto_injected)
        return true;
    return HasUserItemCustomizations(item);
}

} // namespace econ
} // namespace gbe

#endif // GBE_ECON_ITEM_PERSISTENCE_POLICY_H
