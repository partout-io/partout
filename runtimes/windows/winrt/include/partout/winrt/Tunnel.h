// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/frontend/BaseTunnel.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout::WinRT {
// Serialize calls as required by BaseTunnel. Polls deliver on a background thread.
class Tunnel final : public BaseTunnel {
public:
    PARTOUT_RUNTIME_API Tunnel(
        std::optional<std::wstring> package_family, std::string server_uri, std::string environment_prefix
    );

    PARTOUT_RUNTIME_API ~Tunnel() override;
    PARTOUT_RUNTIME_API void Subscribe(Handler handler) override;
    PARTOUT_RUNTIME_API void Unsubscribe() override;

    PARTOUT_RUNTIME_API void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const override;
    PARTOUT_RUNTIME_API void Prepare(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Connect(
        const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}
    ) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;

    PARTOUT_RUNTIME_API std::optional<TunnelEnvironment> Environment(const std::string &id) const override;
    PARTOUT_RUNTIME_API std::map<std::string, TunnelEnvironment> AllEnvironments() const override;

private:
    using Deadline = std::chrono::steady_clock::time_point;
    static Deadline NewDeadline();
    static Models::TunnelStatus::eTunnelStatus DecodeStatus(
        winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus status
    );
    auto ToEntry(const Models::TaggedProfile &profile) const;
    void Change(const std::function<void(Deadline)> &operation);
    void Publish(Deadline deadline, bool initial = false);
    Observation Read(Deadline deadline) const;

    const std::wstring package_family_;
    const std::string server_uri_;
    const std::string environment_prefix_;
    mutable std::mutex mutex_;
    Handler handler_;
    std::condition_variable wake_;
    std::thread poller_;
};
}
