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
// Operations may run concurrently on background threads. Implementations
// serialize access to their state. Subscribe before operations and unsubscribe
// after they finish.
class BaseTunnel {
public:
    virtual ~BaseTunnel() = default;

    struct Observation final {
        std::vector<Models::TunnelSnapshot> snapshots;
        std::map<std::string, PartoutError> errors;
        // A one-shot failure from an operation that completed after returning.
        std::optional<PartoutError> failure;
        // A native connect or disconnect operation is in progress.
        bool busy = false;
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
    // Connect and Disconnect may complete asynchronously. Observe status and late failures.
    virtual void Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}) = 0;
    virtual void Disconnect(const std::string &id) = 0;
    virtual void Remove(const std::string &id) = 0;

    virtual std::optional<TunnelEnvironment> Environment(const std::string &id) const = 0;
    virtual std::map<std::string, TunnelEnvironment> AllEnvironments() const = 0;
};
}
