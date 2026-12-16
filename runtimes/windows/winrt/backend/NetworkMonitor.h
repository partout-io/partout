// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace Partout {
class NetworkMonitor final {
public:
    struct Path final {
        uint32_t ipv4 = 0;
        uint32_t ipv6 = 0;

        bool operator==(const Path &other) const {
            return ipv4 == other.ipv4 && ipv6 == other.ipv6;
        }
    };

    static Path PhysicalPath();
    static Path SelectPhysical(
        const MIB_IPINTERFACE_ROW *interfaces, size_t interface_count,
        const MIB_IPFORWARD_ROW2 *routes, size_t route_count
    );

    NetworkMonitor();
    ~NetworkMonitor();

    // Callback arguments are (reachable, path_changed). The initial snapshot
    // reports path_changed=false; duplicate snapshots do not invoke the callback.
    void Start(std::function<void(bool, bool)> notify);
    void Stop();

private:
    struct State;
    std::shared_ptr<State> state_;
    winrt::Windows::Networking::Connectivity::NetworkInformation::NetworkStatusChanged_revoker
        registration_;
};
} // namespace Partout
