// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout.h>
#include <partout/models/TunnelControllerOptions.h>
#include <cstdint>
#include <vector>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout::Models {
struct DNSModule;
struct IPModule;
struct IPSettings;
struct Route;
} // namespace Partout::Models

namespace Partout::WinRT {

// Validated channel settings from negotiated IP/DNS modules.
class NetworkSettings final {
public:
    explicit NetworkSettings(const char *json, Models::TunnelControllerOptions controller_options = {});

    const auto &IPv4() const {
        return ipv4_;
    }

    const auto &IPv6() const {
        return ipv6_;
    }

    const auto &Routes() const {
        return routes_;
    }

    const auto &Domains() const {
        return domains_;
    }

    uint32_t MTU() const {
        return mtu_;
    }

    uint32_t MaxFrame() const;

private:
    using HostName = winrt::Windows::Networking::HostName;
    using HostNameType = winrt::Windows::Networking::HostNameType;
    using VpnRoute = winrt::Windows::Networking::Vpn::VpnRoute;
    using RouteList = winrt::Windows::Foundation::Collections::IVector<VpnRoute>;

    void ApplyIP(const Models::IPModule &settings);
    void ApplyAddresses(const Models::IPSettings &settings, HostNameType family);
    void ApplyDNS(const Models::DNSModule &settings);
    void ApplyMTU(int32_t mtu);
    void Validate() const;

    static HostName ParseAddress(const winrt::hstring &text, HostNameType family);
    static VpnRoute ParseSubnet(const winrt::hstring &text, HostNameType family, bool network);
    static RouteList ReadRoutes(const std::vector<Models::Route> &settings, RouteList routes,
                                HostNameType family, bool included);

    winrt::Windows::Foundation::Collections::IVector<HostName> ipv4_ =
        winrt::single_threaded_vector<HostName>();
    winrt::Windows::Foundation::Collections::IVector<HostName> ipv6_ =
        winrt::single_threaded_vector<HostName>();
    winrt::Windows::Networking::Vpn::VpnRouteAssignment routes_;
    winrt::Windows::Networking::Vpn::VpnDomainNameAssignment domains_;
    uint32_t mtu_ = 1400;
    static constexpr uint32_t encapsulation_headroom = 100;
};

bool ConfigureSockets(
    void *ctx,
    const partout_reachability *reachability,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept;

} // namespace Partout::WinRT
