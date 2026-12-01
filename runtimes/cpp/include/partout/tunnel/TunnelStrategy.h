// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/PartoutError.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include "TunnelCredentials.h"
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

    virtual void Save(const Models::TaggedProfile &profile) = 0;
    virtual void Connect(const std::string &id) = 0;
    virtual void ConnectWithCredentials(const std::string &, const TunnelCredentials &) {
        throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
    }
    virtual void Disconnect(const std::string &id) = 0;
    virtual void Remove(const std::string &id) = 0;

    virtual void Cancel() noexcept {}
};

}
