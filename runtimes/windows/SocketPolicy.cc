// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "SocketPolicy.h"
#include <ws2tcpip.h>
#include <system_error>

namespace {
void CheckSocket(int result) {
    if (result == SOCKET_ERROR)
        throw std::system_error(WSAGetLastError(), std::system_category(), "Socket configuration");
}
} // namespace

bool Partout::Winsock::ConfigureSockets(
    const partout_socket_descriptor *sockets, size_t count,
    DWORD ipv4, DWORD ipv6, const API &api
) {
    if (count && !sockets) return false;
    for (size_t i = 0; i < count; ++i) {
        const SOCKET socket = static_cast<SOCKET>(sockets[i]);
        WSAPROTOCOL_INFOW protocol{};
        int length = sizeof(protocol);
        CheckSocket(api.getsockopt(socket, SOL_SOCKET, SO_PROTOCOL_INFOW, reinterpret_cast<char *>(&protocol), &length));
        if (protocol.iAddressFamily == AF_INET6) {
            DWORD only = 1;
            length = sizeof(only);
            CheckSocket(api.getsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<char *>(&only), &length));
            if (!ipv6 && (only || !ipv4)) return false;
            if (ipv6) {
                CheckSocket(api.setsockopt(
                    socket, IPPROTO_IPV6, IPV6_UNICAST_IF, reinterpret_cast<const char *>(&ipv6), sizeof(ipv6)
                ));
                if (api.check_interface) api.check_interface(socket, IPPROTO_IPV6, IPV6_UNICAST_IF, ipv6);
            }
            if (only || !ipv4) continue;
        } else if (protocol.iAddressFamily != AF_INET || !ipv4) {
            return false;
        }
        // Winsock takes only the IPv4 index in network order, including on dual-stack sockets.
        const DWORD index = htonl(ipv4);
        CheckSocket(api.setsockopt(
            socket, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char *>(&index), sizeof(index)
        ));
        if (api.check_interface) api.check_interface(socket, IPPROTO_IP, IP_UNICAST_IF, ipv4);
    }
    return true;
}
