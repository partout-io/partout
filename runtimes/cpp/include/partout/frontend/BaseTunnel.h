// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/TunnelEnvironment.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Partout {
// Call from a serialized background executor. Cancel may run concurrently.
class BaseTunnel {
public:
    virtual ~BaseTunnel() = default;

    virtual std::vector<Models::TunnelSnapshot> Fetch() = 0;
    virtual std::map<std::string, PartoutError> ObservationErrors() const = 0;
    virtual std::optional<TunnelEnvironment> Environment(const std::string &id) const = 0;
    virtual std::map<std::string, TunnelEnvironment> AllEnvironments() const = 0;

    virtual void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const = 0;
    virtual void Prepare(const std::vector<Models::TaggedProfile> &profiles) = 0;
    virtual void Save(const Models::TaggedProfile &profile) = 0;
    virtual void Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}) = 0;
    virtual void Disconnect(const std::string &id) = 0;
    virtual void Remove(const std::string &id) = 0;

    virtual std::optional<std::string> PendingProfile() const = 0;
    virtual void Advance() = 0;
    virtual void Cancel() noexcept = 0;
};
}
