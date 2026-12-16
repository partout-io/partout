// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "backend/NetworkMonitor.h"
#include <cassert>
#include <array>
#include <ipifcons.h>

int main() {
    using namespace Partout;
    std::array<MIB_IPINTERFACE_ROW, 4> interfaces{};
    std::array<MIB_IPFORWARD_ROW2, 4> routes{};
    for (size_t i = 0; i < interfaces.size(); ++i) {
        auto &ip = interfaces[i];
        ip.InterfaceIndex = i % 2 ? 7 : 3;
        ip.InterfaceLuid.Info.IfType = i % 2 ? IF_TYPE_IEEE80211 : IF_TYPE_ETHERNET_CSMACD;
        ip.Connected = TRUE;
        ip.Family = i < 2 ? AF_INET : AF_INET6;
        ip.Metric = i % 2 ? 10 : 20;
        routes[i].InterfaceIndex = ip.InterfaceIndex;
        routes[i].DestinationPrefix.Prefix.si_family = ip.Family;
        routes[i].ValidLifetime = 100;
    }
    const auto select_path = [&] {
        return NetworkMonitor::SelectPhysical(interfaces.data(), interfaces.size(), routes.data(), routes.size());
    };
    const auto wifi = select_path();
    assert(wifi.ipv4 == 7 && wifi.ipv6 == 7);
    routes[3].Metric = 30;
    const auto handoff = select_path();
    assert(handoff.ipv4 == 7 && handoff.ipv6 == 3 && !(handoff == wifi));
    assert(select_path() == handoff);
    routes[1].DestinationPrefix.PrefixLength = 1;
    assert(select_path().ipv4 == 3);
    routes[0].ValidLifetime = 0;
    assert(select_path().ipv4 == 7); // LAN only, prefer the lower interface metric.
    interfaces[1].Connected = FALSE;
    assert(select_path().ipv4 == 3);
    interfaces[0].InterfaceLuid.Info.IfType = IF_TYPE_PPP;
    assert(select_path().ipv4 == 0);
    assert(NetworkMonitor::SelectPhysical(nullptr, 0, nullptr, 0) == NetworkMonitor::Path{});

    winrt::init_apartment(winrt::apartment_type::multi_threaded);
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
