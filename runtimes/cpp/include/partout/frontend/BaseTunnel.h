// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/TunnelEnvironment.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Partout {
// Call from a serialized background executor.
class BaseTunnel {
public:
    virtual ~BaseTunnel() = default;

    struct Observation final {
        std::vector<Models::TunnelSnapshot> snapshots;
        std::map<std::string, PartoutError> errors;
    };

    // nullopt means observation failed. An empty snapshot list is a valid result.
    using Handler = std::function<void(std::optional<Observation>)>;

    // One subscriber. Deliver the initial state and subsequent updates in order.
    // Handlers must not reenter the tunnel. Unsubscribe waits for delivery to stop.
    virtual void Subscribe(Handler handler) = 0;
    virtual void Unsubscribe() = 0;

    virtual void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const = 0;
    virtual void Prepare(const std::vector<Models::TaggedProfile> &profiles) = 0;
    virtual void Save(const Models::TaggedProfile &profile) = 0;
    // Return once the tunnel is active or throw if the connection fails.
    virtual void Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}) = 0;
    virtual void Disconnect(const std::string &id) = 0;
    virtual void Remove(const std::string &id) = 0;

    virtual std::optional<TunnelEnvironment> Environment(const std::string &id) const = 0;
    virtual std::map<std::string, TunnelEnvironment> AllEnvironments() const = 0;
};
}
