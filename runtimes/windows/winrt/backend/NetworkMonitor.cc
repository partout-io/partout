// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "NetworkMonitor.h"
#include <ipifcons.h>
#include <mutex>
#include <optional>
#include <utility>

namespace {
struct Candidate final {
    uint32_t index = 0;
    uint64_t cost = 0;

    void Consider(uint32_t new_index, uint64_t new_cost) {
        if (!index || new_cost < cost || (new_cost == cost && new_index < index)) {
            index = new_index;
            cost = new_cost;
        }
    }
};
} // namespace

namespace Partout {
NetworkMonitor::Path NetworkMonitor::SelectPhysical(
    const MIB_IPINTERFACE_ROW *interfaces, size_t interface_count,
    const MIB_IPFORWARD_ROW2 *routes, size_t route_count
) {
    Candidate ipv4, ipv6, lan4, lan6;
    for (size_t i = 0; i < interface_count; ++i) {
        const auto &ip = interfaces[i];
        if (!ip.Connected || (ip.Family != AF_INET && ip.Family != AF_INET6)) continue;
        const auto type = ip.InterfaceLuid.Info.IfType;
        if (type != IF_TYPE_ETHERNET_CSMACD && type != IF_TYPE_IEEE80211 &&
            type != IF_TYPE_WWANPP && type != IF_TYPE_WWANPP2) continue;

        // A connected LAN can reach a local server without a default gateway.
        // Rank it after every usable default, ignoring the VPN's split /1 routes.
        auto &best = ip.Family == AF_INET ? ipv4 : ipv6;
        auto &lan = ip.Family == AF_INET ? lan4 : lan6;
        lan.Consider(ip.InterfaceIndex, ip.Metric);
        for (size_t j = 0; j < route_count; ++j) {
            const auto &route = routes[j];
            if (route.InterfaceIndex != ip.InterfaceIndex || route.DestinationPrefix.Prefix.si_family != ip.Family ||
                route.DestinationPrefix.PrefixLength || !route.ValidLifetime) continue;
            best.Consider(ip.InterfaceIndex, uint64_t{ip.Metric} + route.Metric);
        }
    }
    return {ipv4.index ? ipv4.index : lan4.index, ipv6.index ? ipv6.index : lan6.index};
}

NetworkMonitor::Path NetworkMonitor::PhysicalPath() {
    MIB_IPINTERFACE_TABLE *interfaces = nullptr;
    auto status = GetIpInterfaceTable(AF_UNSPEC, &interfaces);
    if (status == ERROR_NOT_FOUND) return {};
    if (status != NO_ERROR) throw winrt::hresult_error(HRESULT_FROM_WIN32(status));
    const std::unique_ptr<MIB_IPINTERFACE_TABLE, decltype(&FreeMibTable)> owned_interfaces(interfaces, FreeMibTable);

    MIB_IPFORWARD_TABLE2 *routes = nullptr;
    status = GetIpForwardTable2(AF_UNSPEC, &routes);
    if (status != NO_ERROR && status != ERROR_NOT_FOUND) throw winrt::hresult_error(HRESULT_FROM_WIN32(status));
    const std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(&FreeMibTable)> owned_routes(routes, FreeMibTable);
    return SelectPhysical(
        interfaces->Table, interfaces->NumEntries,
        routes ? routes->Table : nullptr, routes ? routes->NumEntries : 0
    );
}

struct NetworkMonitor::State final {
    std::mutex mutex;
    std::function<void(bool, bool)> notify;
    std::optional<Path> path;

    void Refresh() noexcept {
        try {
            std::lock_guard lock(mutex);
            if (!notify) return;
            const auto current = PhysicalPath();
            if (path && *path == current) return;
            const bool changed = path.has_value();
            path = current;
            // Delegate removal takes this same lock, draining borrowed contexts.
            notify(current.ipv4 || current.ipv6, changed);
        } catch (...) {
            // Transient route-query failures must not escape a system callback.
        }
    }
};

NetworkMonitor::NetworkMonitor() : state_(std::make_shared<State>()) {}

NetworkMonitor::~NetworkMonitor() {
    Stop();
}

void NetworkMonitor::Start(std::function<void(bool, bool)> notify) {
    Stop();
    {
        std::lock_guard lock(state_->mutex);
        state_->notify = std::move(notify);
    }
    // A queued system event may outlive the subscription. Locking a weak state
    // reference avoids retaining or dereferencing the destroyed monitor.
    const std::weak_ptr<State> weak = state_;
    registration_ =
        winrt::Windows::Networking::Connectivity::NetworkInformation::NetworkStatusChanged(
            winrt::auto_revoke, [weak](auto const &) {
                if (auto state = weak.lock()) state->Refresh();
            });
    // Subscribe before querying so a transition during startup is not missed.
    state_->Refresh();
}

void NetworkMonitor::Stop() {
    {
        // Wait for any active notification and disable delivery before revoking;
        // an already queued event then sees an empty callback and does nothing.
        std::lock_guard lock(state_->mutex);
        state_->notify = nullptr;
        state_->path = {};
    }
    registration_.revoke();
}
} // namespace Partout
