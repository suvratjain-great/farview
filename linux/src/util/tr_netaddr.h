#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Loopback, RFC 1918, CGNAT (100.64/10, used by Tailscale) and link-local. */
static inline bool tr_ipv4_is_private(uint32_t host_order) {
    return (host_order & 0xFF000000u) == 0x7F000000u ||
           (host_order & 0xFF000000u) == 0x0A000000u ||
           (host_order & 0xFFF00000u) == 0xAC100000u ||
           (host_order & 0xFFFF0000u) == 0xC0A80000u ||
           (host_order & 0xFFC00000u) == 0x64400000u ||
           (host_order & 0xFFFF0000u) == 0xA9FE0000u;
}

/* Fails closed: anything that does not parse is not private. */
static inline bool tr_ip_is_private(const char *ip) {
    if (!ip || !ip[0]) return false;
    struct in_addr v4;
    if (inet_pton(AF_INET, ip, &v4) == 1) return tr_ipv4_is_private(ntohl(v4.s_addr));
    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip, &v6) != 1) return false;
    if (IN6_IS_ADDR_V4MAPPED(&v6)) {
        uint32_t a = 0;
        memcpy(&a, v6.s6_addr + 12, 4);
        return tr_ipv4_is_private(ntohl(a));
    }
    return IN6_IS_ADDR_LOOPBACK(&v6) || IN6_IS_ADDR_LINKLOCAL(&v6) ||
           (v6.s6_addr[0] & 0xFE) == 0xFC;
}
