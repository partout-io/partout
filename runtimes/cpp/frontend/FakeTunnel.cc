// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/frontend/FakeTunnel.h>
#include <algorithm>

namespace Partout {
void FakeTunnel::Prepare(const std::vector<Models::TaggedProfile> &profiles) {
    CheckCancellation();
    for (const auto &profile : profiles) Save(profile);
}

void FakeTunnel::Save(const Models::TaggedProfile &profile) {
    CheckCancellation();
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == profile.id) return;
    }
    Models::TunnelSnapshot snapshot{};
    snapshot.id = profile.id;
    snapshot.status.value = Models::TunnelStatus::inactive;
    tunnels_.push_back(snapshot);
}

void FakeTunnel::Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials) {
    CheckCancellation();
    if (credentials) throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
    Save(profile);
    for (auto &tunnel : tunnels_) {
        tunnel.isEnabled = tunnel.id == profile.id;
        tunnel.status.value = tunnel.isEnabled ? Models::TunnelStatus::active : Models::TunnelStatus::inactive;
    }
}

void FakeTunnel::Disconnect(const std::string &id) {
    CheckCancellation();
    for (auto &tunnel : tunnels_) {
        if (tunnel.id != id) continue;
        tunnel.isEnabled = false;
        tunnel.status.value = Models::TunnelStatus::inactive;
    }
}

void FakeTunnel::Remove(const std::string &id) {
    CheckCancellation();
    tunnels_.erase(std::remove_if(tunnels_.begin(), tunnels_.end(), [&](const auto &t) {
        return t.id == id;
    }), tunnels_.end());
}
}
