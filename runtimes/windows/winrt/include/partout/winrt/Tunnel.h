// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/frontend/BaseTunnel.h>
#include <memory>

namespace Partout::WinRT {
class Tunnel final : public Partout::BaseTunnel {
public:
    PARTOUT_RUNTIME_API Tunnel(
        std::string server_uri, std::string environment_prefix,
        std::chrono::milliseconds handover_timeout = HandoverTimeout
    );
    PARTOUT_RUNTIME_API ~Tunnel() override;

private:
    // Validate against the committed snapshot before writing to the external store.
    PARTOUT_RUNTIME_API void CheckProfile(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const override;

    PARTOUT_RUNTIME_API void PrepareProfiles(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void SaveProfile(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void DeleteProfile(const std::string &id) override;
    PARTOUT_RUNTIME_API void StartConnection(const std::string &id) override;
    PARTOUT_RUNTIME_API void StartWithCredentials(const std::string &id, const TunnelCredentials &credentials) override;
    PARTOUT_RUNTIME_API void StopConnection(const std::string &id) override;

    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> ReadSnapshots() override;
    PARTOUT_RUNTIME_API std::map<std::string, PartoutError> ReadErrors() const override;
    PARTOUT_RUNTIME_API std::optional<TunnelEnvironment> OpenEnvironment(const std::string &id) const override;

    void WillRemove(const std::string &id) override;

    void Synchronize(const std::optional<std::string> &requested);
    void SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials);

    struct ProfileView;
    std::unique_ptr<ProfileView> view_;
    std::string server_uri_;
    std::string environment_prefix_;
    std::map<std::string, PartoutError> errors_;
};
}
