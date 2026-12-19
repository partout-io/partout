// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/PartoutError.h>
#include <chrono>
#include <partout/Export.h>
#include <partout/Runtime.h>
#include <winsock2.h>
#include <ws2ipdef.h>
#include <netioapi.h>
#include <partout/tunnel/TunnelStrategy.h>
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout {
class WinRTTunnelStrategy final : public TunnelStrategy {
public:
    // Maximum wait for a connect request, including credentials and engine startup.
    static constexpr auto ConnectRequestTimeout = std::chrono::seconds(120);
    // Default wait for native management operations, such as enumeration or disconnection.
    static constexpr auto ManagementOperationTimeout = std::chrono::seconds(60);
    // Delay between checks for asynchronous completion, cancellation, or timeout.
    static constexpr auto AsyncPollInterval = std::chrono::milliseconds(20);

    PARTOUT_RUNTIME_API static std::optional<std::string> DecodeId(const winrt::hstring &xml);
    PARTOUT_RUNTIME_API static bool NamesEqual(const winrt::hstring &left, const winrt::hstring &right);
    PARTOUT_RUNTIME_API static std::optional<winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus> ReadConnectionStatus(
        const std::function<winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus()> &read,
        std::optional<PartoutError> &error
    );
    PARTOUT_RUNTIME_API static std::optional<Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const MIB_IF_ROW2 &row);

    // Use the same nonempty environment prefix as VpnChannelRuntime.
    PARTOUT_RUNTIME_API explicit WinRTTunnelStrategy(
        const std::string &server_uri,
        std::string environment_prefix = Runtime::DefaultEnvironmentPrefix
    );

    PARTOUT_RUNTIME_API ~WinRTTunnelStrategy() override;

    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> Fetch() override;
    PARTOUT_RUNTIME_API std::map<std::string, PartoutError> ObservationErrors() const override;
    PARTOUT_RUNTIME_API std::optional<TunnelEnvironmentReader> Environment(const std::string &id) const override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Connect(const std::string &id) override;
    PARTOUT_RUNTIME_API void ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;
    PARTOUT_RUNTIME_API void Cancel() noexcept override;
private:
    std::string server_uri_;
    std::string environment_prefix_;
    std::atomic_bool canceled_{false};
    std::map<std::string, PartoutError> observation_errors_;
};
}
