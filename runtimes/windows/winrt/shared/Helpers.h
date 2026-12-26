// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <partout/models/TunnelStatus.h>
#include <optional>
#include <string>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout::WinRT {
class Apartment final {
public:
    static void EnsureMultithreaded();

    explicit Apartment(bool allow_sta = false);
    ~Apartment();
    Apartment(const Apartment &) = delete;
    Apartment &operator=(const Apartment &) = delete;
private:
    bool initialized_ = false;
};

winrt::hstring PackageFamily();
std::optional<Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const winrt::hstring &name);

Models::TunnelStatus::eTunnelStatus DecodeVpnStatus(winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus status);

namespace Coder {
winrt::hstring EncodeId(const std::string &id);
std::optional<std::string> DecodeId(const winrt::hstring &configuration);
} // namespace Coder
} // namespace Partout::WinRT
