// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/frontend/BaseTunnel.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <set>

namespace Partout::WinRT {
class Tunnel : public Partout::BaseTunnel {
public:
    static constexpr auto HandoverTimeout = std::chrono::seconds(60);

    PARTOUT_RUNTIME_API Tunnel(
        std::string server_uri, std::string environment_prefix,
        std::chrono::milliseconds handover_timeout = HandoverTimeout
    );
    PARTOUT_RUNTIME_API ~Tunnel() override;

    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> Fetch() override;
    PARTOUT_RUNTIME_API std::map<std::string, PartoutError> ObservationErrors() const override;
    PARTOUT_RUNTIME_API std::optional<TunnelEnvironment> Environment(const std::string &id) const override;
    PARTOUT_RUNTIME_API std::map<std::string, TunnelEnvironment> AllEnvironments() const override;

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

    PARTOUT_RUNTIME_API std::optional<std::string> PendingProfile() const override;
    PARTOUT_RUNTIME_API void Advance() override;
    void Cancel() noexcept override { canceled_ = true; }

private:
    Models::TunnelStatus::eTunnelStatus StatusFor(
        const std::vector<Models::TunnelSnapshot> &snapshots, const std::string &id
    ) const;
    virtual void Synchronize(
        std::map<std::string, std::optional<Models::TaggedProfile>> &pending,
        const std::optional<std::string> &requested
    );
    virtual void SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials = nullptr);
    virtual std::vector<Models::TunnelSnapshot> ReadSnapshots();
    virtual std::optional<TunnelEnvironment> OpenEnvironment(const std::string &id) const;

    std::atomic_bool canceled_{false};
    std::optional<Models::TaggedProfile> pending_profile_;
    std::optional<TunnelCredentials> pending_credentials_;
    std::map<std::string, TunnelEnvironment> environments_;
    std::set<std::string> pending_removals_;
    bool connection_requested_ = false;
    bool saw_connecting_ = false;
    std::chrono::steady_clock::time_point handover_started_;
    std::chrono::milliseconds handover_timeout_;

    struct ProfileView;
    std::unique_ptr<ProfileView> view_;
    std::string server_uri_;
    std::string environment_prefix_;
    std::map<std::string, PartoutError> errors_;
};
}
