// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "backend/Channel.h"
#include "backend/NetworkMonitor.h"
#include "backend/NetworkSettings.h"
#include <cassert>
#include <array>
#include <cstdio>

namespace {
void CheckSocketAdapter(int family, uint32_t index) {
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
    const partout_reachability info{index != 0, index};
    const partout_reachability offline{false, index};
    const partout_reachability missing{true, 0};
    const partout_reachability invalid{true, UINT32_MAX};
    assert(!configure(nullptr, nullptr, &descriptor, 1));
    assert(!configure(nullptr, &offline, &descriptor, 1));
    assert(!configure(nullptr, &missing, &descriptor, 1));
    assert(!configure(nullptr, &invalid, &descriptor, 1));
    const bool configured = configure(nullptr, &info, &descriptor, 1);
    // A missing family must never cause a fallback to a different adapter.
    MIB_IPINTERFACE_ROW row{};
    InitializeIpInterfaceEntry(&row);
    row.Family = static_cast<ADDRESS_FAMILY>(family);
    row.InterfaceIndex = index;
    assert(configured == (index && GetIpInterfaceEntry(&row) == NO_ERROR && row.Connected));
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
        const DWORD actual = read_index();
        std::fprintf(stderr, "family=%d adapter=%u readback=%lu\n", family, index, actual);
        assert(actual == index);
        const DWORD reset = 0;
        assert(setsockopt(fd, level, option, reinterpret_cast<const char *>(&reset), sizeof(reset)) == 0);
        assert(read_index() == 0);
        assert(configure(nullptr, &info, &descriptor, 1));
        assert(read_index() == index);
    }
    closesocket(fd);
}
} // namespace

int main() {
    using namespace Partout::WinRT;
    const winrt::guid wifi{1, 0, 0, {}}, ethernet{2, 0, 0, {}}, mobile{3, 0, 0, {}};
    NetworkMonitor::Path path;
    assert(path.Update(wifi, 10));

    // Both adapters remain connected with InternetAccess. Enumeration must not
    // keep Wi-Fi selected once Ethernet has a lower combined default-route cost.
    const NetworkMonitor::Preference wifi_preference{3, 50}, ethernet_preference{3, 10};
    const std::array adapters{wifi, ethernet};
    const std::array preferences{wifi_preference, ethernet_preference};
    const auto preference = [&](size_t i) { return std::optional{preferences[i]}; };
    NetworkMonitor::Path handoff;
    const auto initial = NetworkMonitor::SelectPhysical(1, preference);
    assert(initial && adapters[*initial] == wifi);
    assert(handoff.Update(adapters[*initial], 10));
    const auto selected = NetworkMonitor::SelectPhysical(adapters.size(), preference);
    assert(selected && adapters[*selected] == ethernet);
    assert(handoff.Update(adapters[*selected], 20));
    assert(!handoff.Update(adapters[*selected], 20));
    assert(!NetworkMonitor::SelectPhysical(0, preference));
    assert(!NetworkMonitor::SelectPhysical(2, [](size_t) { return std::nullopt; }));
    assert((NetworkMonitor::Preference{3, 5}.IsBetterThan(ethernet_preference)));
    assert((ethernet_preference.IsBetterThan(NetworkMonitor::Preference{3, std::nullopt})));
    assert((NetworkMonitor::Preference{3, std::nullopt}.IsBetterThan(NetworkMonitor::Preference{1, std::nullopt})));
    // A cheaper LAN or captive portal must not displace the Internet path.
    const std::array<NetworkMonitor::Preference, 3> paths{{{1, 1}, {2, 5}, {3, 50}}};
    const auto candidate = [&](size_t i) { return std::optional{paths[i]}; };
    assert(NetworkMonitor::SelectPhysical(2, candidate) == 1);
    assert(NetworkMonitor::SelectPhysical(3, candidate) == 2);
    assert(!paths[0].IsBetterThan(paths[2]));
    const std::array<NetworkMonitor::Preference, 3> tied{{{1, 10}, {3, 10}, {3, 10}}};
    assert(NetworkMonitor::SelectPhysical(tied.size(), [&](size_t i) { return tied[i]; }) == 1);
    assert(NetworkMonitor::SelectPhysical(2, [](size_t i) {
        return NetworkMonitor::Preference{i ? 3u : 1u, std::nullopt};
    }) == 1);
    assert(!path.Update(wifi, 10));
    assert(path.Update(wifi, 11));
    assert(path.Update(ethernet, 11));
    assert(!path.Update(ethernet, 11));
    assert(path.Update(mobile, 30));
    assert(path.Update({}, 0));
    assert(!path.Update({}, 0));
    assert(path.Update(wifi, 10));

    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    NetworkMonitor monitor;
    unsigned calls = 0;
    uint32_t selected_index = 0;
    monitor.Start([&](uint32_t index, bool changed) {
        assert(!changed);
        selected_index = index;
        ++calls;
    });
    assert(calls == 1);
    monitor.Stop();
    monitor.Start([&](uint32_t, bool changed) {
        assert(!changed);
        ++calls;
    });
    assert(calls == 2);
    monitor.Stop();

    CheckSocketAdapter(AF_INET, selected_index);
    CheckSocketAdapter(AF_INET6, selected_index);
    // A different supplied index must win over the current physical profile.
    DWORD loopback = 0;
    assert(GetBestInterface(htonl(INADDR_LOOPBACK), &loopback) == NO_ERROR);
    CheckSocketAdapter(AF_INET, loopback);
    CheckSocketAdapter(AF_INET, selected_index);
    CheckSocketAdapter(AF_INET6, selected_index);
    Channel channel{winrt::Windows::Networking::Vpn::VpnChannel{nullptr}};
    auto tun = channel.MakeTun();
    uint32_t ipv4, ipv6;
    channel.SetInterfaceIndex(loopback);
    assert(channel.PhysicalInterfaces(&ipv4, &ipv6) && ipv4 == loopback);
    assert(tun->PhysicalInterfaces(&ipv4, &ipv6) && ipv4 == loopback);
    channel.SetInterfaceIndex(0);
    assert(!channel.PhysicalInterfaces(&ipv4, &ipv6) && !ipv4 && !ipv6);
    assert(!tun->PhysicalInterfaces(&ipv4, &ipv6) && !ipv4 && !ipv6);
    WSACleanup();
}
