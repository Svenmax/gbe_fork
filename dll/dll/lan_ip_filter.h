#ifndef GBE_LAN_IP_FILTER_H
#define GBE_LAN_IP_FILTER_H

#include <cstdint>

namespace gbe {
namespace net {

// Rejects poisoned IPv4 addresses (host byte order) that break Valve SteamNetworkingSockets
// or point into local proxy fake-IP pools, while preserving 100% of physical LAN & virtual-LAN
// ranges (10/8, 172.16/12, 192.168/16, 26/8 Radmin VPN, 25/8 Hamachi, 100.64/10 Tailscale, etc.):
// - 0.0.0.0/8 ("this" network)
// - 169.254.0.0/16 (Windows APIPA link-local; hardcoded by SteamNetworkingSockets as SDR FakeIP)
// - 198.18.0.0/15  (Clash / Mihomo TUN Fake-IP pool)
// - 224.0.0.0/4 (multicast) and 240.0.0.0/4 (Class E reserved / Surge & Sing-box Fake-IP / 255.255.255.255)
inline constexpr bool IsPoisonConnectIPv4(uint32_t host_order_ip) noexcept
{
    if ((host_order_ip & 0xFF000000u) == 0u) // 0.0.0.0/8
        return true;
    if (host_order_ip >= 0xE0000000u) // 224.0.0.0/4 multicast + 240.0.0.0/4 Class E + broadcast
        return true;
    if ((host_order_ip & 0xFFFF0000u) == 0xA9FE0000u) // 169.254.0.0/16
        return true;
    if ((host_order_ip & 0xFFFE0000u) == 0xC6120000u) // 198.18.0.0/15
        return true;
    return false;
}

// For LAN UDP broadcast & peer-derived own_ip, also exclude 127.0.0.0/8 loopback so a local
// loopback packet never overwrites a routable LAN / virtual-LAN IP.
inline constexpr bool IsPoisonLanAnnounceIPv4(uint32_t host_order_ip) noexcept
{
    if ((host_order_ip & 0xFF000000u) == 0x7F000000u) // 127.0.0.0/8
        return true;
    return IsPoisonConnectIPv4(host_order_ip);
}

} // namespace net
} // namespace gbe

#endif // GBE_LAN_IP_FILTER_H
