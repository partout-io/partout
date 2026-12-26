// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/frontend/FakeTunnelStrategy.h>
#include <algorithm>

namespace Partout {
std::vector<Models::TunnelSnapshot> FakeTunnelStrategy::Fetch() {
    return tunnels_;
}

void FakeTunnelStrategy::Save(const Models::TaggedProfile &profile) {
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == profile.id) return;
    }
    Models::TunnelSnapshot info{};
    info.id = profile.id;
    info.status.value = Models::TunnelStatus::inactive;
    tunnels_.push_back(info);
}

void FakeTunnelStrategy::SetStatus(const std::string &id, Models::TunnelStatus::eTunnelStatus status) {
    for (auto &tunnel : tunnels_) {
        if (tunnel.id != id) continue;
        tunnel.status.value = status;
        tunnel.isEnabled = status != Models::TunnelStatus::inactive;
        return;
    }
    throw PartoutError({Models::PartoutErrorCode::invalidValue});
}

void FakeTunnelStrategy::Connect(const std::string &id) {
    SetStatus(id, Models::TunnelStatus::active);
}

void FakeTunnelStrategy::Disconnect(const std::string &id) {
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == id) {
            SetStatus(id, Models::TunnelStatus::inactive);
            return;
        }
    }
}

void FakeTunnelStrategy::Remove(const std::string &id) {
    tunnels_.erase(std::remove_if(tunnels_.begin(), tunnels_.end(), [&](const auto &t) {
        return t.id == id;
    }), tunnels_.end());
}
}
