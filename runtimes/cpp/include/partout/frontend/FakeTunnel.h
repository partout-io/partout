// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/Export.h>
#include "BaseTunnel.h"

namespace Partout {
// In-memory tunnel registrations for tests and demos.
class FakeTunnel final : public BaseTunnel {
public:
    using BaseTunnel::BaseTunnel;

    PARTOUT_RUNTIME_API void SetStatus(const std::string &id, Models::TunnelStatus::eTunnelStatus status);

private:
    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> ReadSnapshots() override;
    PARTOUT_RUNTIME_API void SaveProfile(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void StartConnection(const std::string &id) override;
    PARTOUT_RUNTIME_API void StopConnection(const std::string &id) override;
    PARTOUT_RUNTIME_API void DeleteProfile(const std::string &id) override;
    std::vector<Models::TunnelSnapshot> tunnels_;
};
}
