/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 * SPDX-License-Identifier: GPL-3.0
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "portable/socket.h"

/* Exercise real Winsock options without requiring a physical network or VPN. */
bool test_pin_loopback(void *ctx, pp_socket_fd fd, const pp_reachability *reachability) {
    (void)reachability;
    const unsigned mask = *(const unsigned *)ctx;
    DWORD index;
    if (mask & 1) {
        struct sockaddr_in local = {0};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (GetBestInterfaceEx((struct sockaddr *)&local, &index) != NO_ERROR) return false;
        index = htonl(index);
        if (setsockopt(fd, IPPROTO_IP, IP_UNICAST_IF, (const char *)&index, sizeof(index))) return false;
    }
    if (mask & 2) {
        struct sockaddr_in6 local = {0};
        local.sin6_family = AF_INET6;
        local.sin6_addr.s6_addr[15] = 1;
        if (GetBestInterfaceEx((struct sockaddr *)&local, &index) != NO_ERROR) return false;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_IF, (const char *)&index, sizeof(index))) return false;
    }
    return true;
}
