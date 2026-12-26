// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/frontend/FakeTunnel.h>
#include <algorithm>

namespace Partout {
std::vector<Models::TunnelSnapshot> FakeTunnel::ReadSnapshots() {
    return tunnels_;
}

void FakeTunnel::SaveProfile(const Models::TaggedProfile &profile) {
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == profile.id) return;
    }
    Models::TunnelSnapshot info{};
    info.id = profile.id;
    info.status.value = Models::TunnelStatus::inactive;
    tunnels_.push_back(info);
}

void FakeTunnel::SetStatus(const std::string &id, Models::TunnelStatus::eTunnelStatus status) {
    for (auto &tunnel : tunnels_) {
        if (tunnel.id != id) continue;
        tunnel.status.value = status;
        tunnel.isEnabled = status != Models::TunnelStatus::inactive;
        return;
    }
    throw PartoutError({Models::PartoutErrorCode::invalidValue});
}

void FakeTunnel::StartConnection(const std::string &id) {
    SetStatus(id, Models::TunnelStatus::active);
}

void FakeTunnel::StopConnection(const std::string &id) {
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == id) {
            SetStatus(id, Models::TunnelStatus::inactive);
            return;
        }
    }
}

void FakeTunnel::DeleteProfile(const std::string &id) {
    tunnels_.erase(std::remove_if(tunnels_.begin(), tunnels_.end(), [&](const auto &t) {
        return t.id == id;
    }), tunnels_.end());
}
}
