// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "backend/NetworkMonitor.h"
#include <partout.h>
#include <cassert>
#include <array>
#include <cstdio>

namespace Partout::WinRT {
bool ConfigureSockets(
    void *ctx,
    const partout_reachability *reachability,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept;
}

namespace {
void CheckSocketAdapter(int family) {
    const auto profile = Partout::WinRT::NetworkMonitor::PhysicalProfile();
    const auto fd = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == INVALID_SOCKET && WSAGetLastError() == WSAEAFNOSUPPORT) return;
    assert(fd != INVALID_SOCKET);
    const bool ipv4 = family == AF_INET;
    const DWORD only = 1;
    if (!ipv4) {
        assert(setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&only), sizeof(only)) == 0);
    }
    const partout_socket_descriptor descriptor = fd;
    const auto configure = Partout::WinRT::ConfigureSockets;
    const bool configured = configure(nullptr, nullptr, &descriptor, 1);
    // A missing family must never cause a fallback to a different adapter.
    MIB_IPINTERFACE_ROW row{};
    InitializeIpInterfaceEntry(&row);
    row.Family = static_cast<ADDRESS_FAMILY>(family);
    if (profile) {
        const GUID id = profile.NetworkAdapter().NetworkAdapterId();
        assert(ConvertInterfaceGuidToLuid(&id, &row.InterfaceLuid) == NO_ERROR);
    }
    assert(configured == (profile && GetIpInterfaceEntry(&row) == NO_ERROR && row.Connected));
    if (configured) {
        const int level = ipv4 ? IPPROTO_IP : IPPROTO_IPV6;
        const int option = ipv4 ? IP_UNICAST_IF : IPV6_UNICAST_IF;
        const auto read_index = [&] {
            DWORD index = 0;
            int length = sizeof(index);
            assert(getsockopt(fd, level, option, reinterpret_cast<char *>(&index), &length) == 0);
            assert(length == sizeof(index));
            return index;
        };
        // Compare two native readbacks. The IPv4 byte-order rule applies to the setter.
        const DWORD actual = read_index();
        NET_IFINDEX index = 0;
        assert(ConvertInterfaceLuidToIndex(&row.InterfaceLuid, &index) == NO_ERROR);
        const DWORD value = ipv4 ? htonl(index) : index;
        assert(setsockopt(fd, level, option, reinterpret_cast<const char *>(&value), sizeof(value)) == 0);
        const DWORD expected = read_index();
        if (!actual || actual != expected) {
            std::fprintf(stderr, "family=%d adapter=%lu readback=%lu expected=%lu\n", family, index, actual, expected);
        }
        assert(actual && actual == expected);
    }
    closesocket(fd);
}
} // namespace

int main() {
    using namespace Partout::WinRT;
    const winrt::guid wifi{1, 0, 0, {}}, ethernet{2, 0, 0, {}}, mobile{3, 0, 0, {}};
    NetworkMonitor::Path path;
    assert(path.Update(wifi, true));

    // Both adapters remain connected with InternetAccess. Enumeration must not
    // keep Wi-Fi selected once Ethernet has a lower combined default-route cost.
    const NetworkMonitor::Preference wifi_preference{3, 50}, ethernet_preference{3, 10};
    const std::array adapters{wifi, ethernet};
    const std::array preferences{wifi_preference, ethernet_preference};
    const auto preference = [&](size_t i) { return std::optional{preferences[i]}; };
    NetworkMonitor::Path handoff;
    const auto initial = NetworkMonitor::SelectPhysical(1, preference);
    assert(initial && adapters[*initial] == wifi);
    assert(handoff.Update(adapters[*initial], true));
    const auto selected = NetworkMonitor::SelectPhysical(adapters.size(), preference);
    assert(selected && adapters[*selected] == ethernet);
    assert(handoff.Update(adapters[*selected], true));
    assert(!handoff.Update(adapters[*selected], true));
    assert(!NetworkMonitor::SelectPhysical(0, preference));
    assert(!NetworkMonitor::SelectPhysical(2, [](size_t) { return std::nullopt; }));
    assert((NetworkMonitor::Preference{3, 5}.IsBetterThan(ethernet_preference)));
    assert((ethernet_preference.IsBetterThan(NetworkMonitor::Preference{3, std::nullopt})));
    assert((NetworkMonitor::Preference{3, std::nullopt}.IsBetterThan(NetworkMonitor::Preference{1, std::nullopt})));
    // Connectivity breaks equal-cost ties, including LAN-only profiles.
    const std::array<NetworkMonitor::Preference, 3> tied{{{1, 10}, {3, 10}, {3, 10}}};
    assert(NetworkMonitor::SelectPhysical(tied.size(), [&](size_t i) { return tied[i]; }) == 1);
    assert(NetworkMonitor::SelectPhysical(2, [](size_t i) {
        return NetworkMonitor::Preference{i ? 3u : 1u, std::nullopt};
    }) == 1);
    assert(!path.Update(wifi, true));
    assert(path.Update(ethernet, true));
    assert(!path.Update(ethernet, true));
    assert(path.Update(mobile, true));
    assert(path.Update({}, false));
    assert(!path.Update({}, false));
    assert(path.Update(wifi, true));

    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    CheckSocketAdapter(AF_INET);
    CheckSocketAdapter(AF_INET6);
    WSACleanup();

    NetworkMonitor monitor;
    unsigned calls = 0;
    monitor.Start([&](bool, bool changed) {
        assert(!changed);
        ++calls;
    });
    assert(calls == 1);
    monitor.Stop();
    monitor.Start([&](bool, bool changed) {
        assert(!changed);
        ++calls;
    });
    assert(calls == 2);
    monitor.Stop();
}
