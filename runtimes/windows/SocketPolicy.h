// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <winsock2.h>
#include <partout.h>

namespace Partout::Winsock {
struct API final {
    decltype(&::getsockopt) getsockopt = &::getsockopt;
    decltype(&::setsockopt) setsockopt = &::setsockopt;
    void (*check_interface)(SOCKET, int level, int option, DWORD expected) = nullptr;
};

// Interface indices are in host order. Zero means the family is unavailable.
bool ConfigureSockets(
    const partout_socket_descriptor *sockets, size_t count,
    DWORD ipv4, DWORD ipv6, const API &api = {}
);
} // namespace Partout::Winsock
