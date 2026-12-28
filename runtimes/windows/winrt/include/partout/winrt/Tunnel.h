// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/frontend/BaseTunnel.h>
#include <partout/winrt/PersistentStore.h>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace Partout::WinRT {
class VpnProfiles;

// Native connection waits release the mutex so polling and disconnection can proceed.
class Tunnel final : public BaseTunnel {
public:
    PARTOUT_RUNTIME_API Tunnel(
        std::optional<std::wstring> package_family, std::string profile_name,
        std::string server_uri, std::string environment_prefix, bool visible = false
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
    void RequireIdle() const;
    std::optional<std::string> SelectedProfileId(const VpnProfiles &native) const;
    void SelectProfile(VpnProfiles &native, const std::string &id) const;
    void DisconnectBeforeConnect(std::unique_lock<std::mutex> &lock, VpnProfiles &native,
                                 const std::string &target);
    void Publish(Deadline deadline, bool initial = false);
    void Publish(const VpnProfiles &profiles, bool initial = false);
    void PublishTransition(const std::string &id, Models::TunnelStatus::eTunnelStatus status);
    void Deliver(std::optional<Observation> update);
    std::optional<Observation> Read(const VpnProfiles &profiles, bool initial);

    const std::wstring package_family_;
    const std::string profile_name_;
    const std::string server_uri_;
    const PersistentStore store_;
    const bool visible_;
    struct Notifications;
    const std::unique_ptr<Notifications> notifications_;
    Handler handler_;
    std::optional<std::pair<std::string, int>> last_logged_status_;
    std::thread poller_;
};
}
