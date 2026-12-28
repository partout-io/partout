// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/frontend/BaseTunnel.h>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace Partout::WinRT {
class VpnProfiles;

// Operations and snapshot delivery are serialized. WinRT completes connections asynchronously.
class Tunnel final : public BaseTunnel {
public:
    PARTOUT_RUNTIME_API Tunnel(
        std::optional<std::wstring> package_family, std::string profile_name,
        std::string server_uri, std::string environment_prefix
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
    void ObserveCompletion(const auto &operation, unsigned &pending);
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
    const std::string environment_prefix_;
    // Completion callbacks may outlive Tunnel. They only notify the poller.
    struct Notifications final {
        std::mutex mutex;
        std::condition_variable wake;
        unsigned pending_connects = 0;
        unsigned pending_disconnects = 0;
        bool switching = false;
        bool Disconnecting() const { return switching || pending_disconnects != 0; }
        bool Busy() const { return Disconnecting() || pending_connects != 0; }
        std::optional<Deadline> refresh_at;
        std::optional<PartoutError> failure;
    };
    const std::shared_ptr<Notifications> notifications_ = std::make_shared<Notifications>();
    Handler handler_;
    std::optional<std::pair<std::string, int>> last_logged_status_;
    std::thread poller_;
};
}
