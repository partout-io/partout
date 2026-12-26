// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/TunnelEnvironment.h>
#include <map>
#include <memory>
#include <stdexcept>

namespace Partout {
class TunnelStrategy {
public:
    virtual ~TunnelStrategy() = default;

    virtual std::vector<Models::TunnelSnapshot> Fetch() = 0;
    virtual std::map<std::string, PartoutError> ObservationErrors() const {
        return {};
    }

    // Check platform constraints before persistence without changing registrations.
    virtual void Validate(const Models::TaggedProfile &, const std::vector<Models::TaggedProfile> &) const {}

    virtual void Prepare(const std::vector<Models::TaggedProfile> &profiles) {
        for (const auto &profile : profiles) Save(profile);
    }

    // Apply committed changes regardless of connection state. The strategy
    // decides when the native registration can be updated.
    virtual void Save(const Models::TaggedProfile &profile) = 0;
    virtual void Connect(const std::string &id) = 0;
    virtual void ConnectWithCredentials(const std::string &, const TunnelCredentials &) {
        throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
    }
    virtual void Disconnect(const std::string &id) = 0;
    virtual void Remove(const std::string &id) = 0;

    // Environments may outlive the strategy and must own their lookup context.
    virtual std::optional<TunnelEnvironment> Environment(const std::string &) const {
        return std::nullopt;
    }

    virtual void Cancel() noexcept {}

private:
    friend class Tunnel;
    // Record a committed deletion before observation. Native removal waits for disconnection.
    virtual void WillRemove(const std::string &) {}
};

}
