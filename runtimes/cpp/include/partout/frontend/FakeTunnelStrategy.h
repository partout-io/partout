// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/Export.h>
#include "TunnelStrategy.h"

namespace Partout {
// In-memory tunnel registrations for tests and demos.
class FakeTunnelStrategy final : public TunnelStrategy {
public:
    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> Fetch() override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Connect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;
    PARTOUT_RUNTIME_API void SetStatus(const std::string &id, Models::TunnelStatus::eTunnelStatus status);

private:
    std::vector<Models::TunnelSnapshot> tunnels_;
};
}
