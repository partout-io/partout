// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <winsock2.h>
#include <ws2ipdef.h>
#include <netioapi.h>
#include <partout/tunnel/TunnelStrategy.h>
#include <atomic>
#include <functional>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout {
namespace WinRT {
class ProfileView;
}

class WinRTTunnelStrategy final : public TunnelStrategy {
public:
    // The VPN plugin resolves the ID against the external profile store.
    PARTOUT_RUNTIME_API WinRTTunnelStrategy(std::string server_uri, std::string environment_prefix);
    PARTOUT_RUNTIME_API ~WinRTTunnelStrategy() override;

    // Validate against the committed snapshot before writing to the external store.
    PARTOUT_RUNTIME_API void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const override;

    PARTOUT_RUNTIME_API void Prepare(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;
    PARTOUT_RUNTIME_API void Connect(const std::string &id) override;
    PARTOUT_RUNTIME_API void ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Cancel() noexcept override;

    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> Fetch() override;
    PARTOUT_RUNTIME_API std::map<std::string, PartoutError> ObservationErrors() const override;
    PARTOUT_RUNTIME_API std::optional<TunnelEnvironment> Environment(const std::string &id) const override;

    using ConnectionStatus = winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus;
    PARTOUT_RUNTIME_API static std::optional<std::string> DecodeId(const winrt::hstring &configuration);
    PARTOUT_RUNTIME_API static bool NamesEqual(const winrt::hstring &a, const winrt::hstring &b);
    PARTOUT_RUNTIME_API static std::optional<ConnectionStatus> ReadConnectionStatus(
        const std::function<ConnectionStatus()> &read, std::optional<PartoutError> &error
    );
    PARTOUT_RUNTIME_API static std::optional<Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const MIB_IF_ROW2 &row);

private:
    bool HandlesLiveSaves() const override {
        return true;
    }

    void Synchronize(const std::optional<std::string> &requested);
    void SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials);
    std::string server_uri_;
    std::string environment_prefix_;
    std::unique_ptr<WinRT::ProfileView> view_;
    std::atomic_bool cancelled_{false};
    std::map<std::string, PartoutError> errors_;
};
}

