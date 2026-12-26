// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/Export.h>
#include "BaseTunnel.h"
#include <atomic>

namespace Partout {
// In-memory tunnel registrations for tests and demos.
class FakeTunnel final : public BaseTunnel {
public:
    std::vector<Models::TunnelSnapshot> Fetch() override { CheckCancellation(); return tunnels_; }
    std::map<std::string, PartoutError> ObservationErrors() const override { return {}; }
    std::optional<TunnelEnvironment> Environment(const std::string &) const override { CheckCancellation(); return {}; }
    std::map<std::string, TunnelEnvironment> AllEnvironments() const override { CheckCancellation(); return {}; }

    void Validate(const Models::TaggedProfile &, const std::vector<Models::TaggedProfile> &) const override {
        CheckCancellation();
    }
    PARTOUT_RUNTIME_API void Prepare(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Connect(
        const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}
    ) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;

    std::optional<std::string> PendingProfile() const override { return {}; }
    void Advance() override {}
    void Cancel() noexcept override { canceled_ = true; }

private:
    void CheckCancellation() const {
        if (canceled_) throw PartoutError({Models::PartoutErrorCode::operationCancelled});
    }

    std::atomic_bool canceled_{false};
    std::vector<Models::TunnelSnapshot> tunnels_;
};
}
