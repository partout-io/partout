// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/Export.h>
#include "BaseTunnel.h"
#include <mutex>

namespace Partout {
// In-memory tunnel registrations for tests and demos.
class FakeTunnel final : public BaseTunnel {
public:
    PARTOUT_RUNTIME_API void Subscribe(Handler handler) override;
    PARTOUT_RUNTIME_API void Unsubscribe() override;
    std::optional<TunnelEnvironment> Environment(const std::string &) const override { return {}; }
    std::map<std::string, TunnelEnvironment> AllEnvironments() const override { return {}; }

    void Validate(const Models::TaggedProfile &, const std::vector<Models::TaggedProfile> &) const override {}
    PARTOUT_RUNTIME_API void Prepare(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Connect(
        const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}
    ) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;

private:
    void Register(const Models::TaggedProfile &profile);
    void Publish();
    std::mutex mutex_;
    Handler handler_;
    std::vector<Models::TunnelSnapshot> tunnels_;
};
}
