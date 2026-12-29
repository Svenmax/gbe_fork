#ifndef GBE_ECON_ITEM_PERSISTENCE_POLICY_H
#define GBE_ECON_ITEM_PERSISTENCE_POLICY_H

#include <cstdint>

namespace gbe {
namespace econ {

// Ephemeral VPK auto-injected items occupy [0x40000001, 0x5FFFFFFF].
// Runtime grants (store purchases, treasures, bundles, tools) MUST use prefixes >= 0x60000000
// so user-acquired items are never mistaken for untouched VPK items and pruned on reload.
inline constexpr uint32_t kDotaVpkAutoIdPrefixBase   = 0x40000000u;
inline constexpr uint32_t kDotaVpkAutoFallbackPrefix = 0x50000000u;
inline constexpr uint64_t kDotaVpkAutoLocalIdMin     = 0x40000001ull;
inline constexpr uint64_t kDotaVpkAutoLocalIdMax     = 0x5FFFFFFFull;

inline constexpr uint32_t kDotaUseItemGrantIdPrefix  = 0x60000000u;
inline constexpr uint32_t kDotaCrateGrantIdPrefix    = 0x61000000u;
inline constexpr uint32_t kDotaBundleGrantIdPrefix   = 0x62000000u;
inline constexpr uint32_t kDotaStoreGrantIdPrefix    = 0x63000000u;

inline constexpr bool IsDotaVpkAutoLocalItemId(uint64_t local_id) noexcept
{
    return local_id >= kDotaVpkAutoLocalIdMin && local_id <= kDotaVpkAutoLocalIdMax;
}

static_assert(!IsDotaVpkAutoLocalItemId(kDotaUseItemGrantIdPrefix + 1ull), "UseItem prefix overlaps VPK auto range");
static_assert(!IsDotaVpkAutoLocalItemId(kDotaCrateGrantIdPrefix + 1ull), "Crate prefix overlaps VPK auto range");
static_assert(!IsDotaVpkAutoLocalItemId(kDotaBundleGrantIdPrefix + 1ull), "Bundle prefix overlaps VPK auto range");
static_assert(!IsDotaVpkAutoLocalItemId(kDotaStoreGrantIdPrefix + 1ull), "Store prefix overlaps VPK auto range");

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
