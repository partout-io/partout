// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/frontend/FakeTunnel.h>
#include <algorithm>

namespace Partout {
void FakeTunnel::Subscribe(Handler handler) {
    handler_ = std::move(handler);
    Publish();
}

void FakeTunnel::Publish() {
    if (handler_) handler_(Observation{tunnels_});
}

void FakeTunnel::Prepare(const std::vector<Models::TaggedProfile> &profiles) {
    for (const auto &profile : profiles) Register(profile);
    Publish();
}

void FakeTunnel::Save(const Models::TaggedProfile &profile) {
    Register(profile);
    Publish();
}

void FakeTunnel::Register(const Models::TaggedProfile &profile) {
    for (const auto &tunnel : tunnels_) {
        if (tunnel.id == profile.id) return;
    }
    Models::TunnelSnapshot snapshot{};
    snapshot.id = profile.id;
    snapshot.status.value = Models::TunnelStatus::inactive;
    tunnels_.push_back(snapshot);
}

void FakeTunnel::Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials) {
    if (credentials) throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
    Register(profile);
    for (auto &tunnel : tunnels_) {
        tunnel.isEnabled = tunnel.id == profile.id;
        tunnel.status.value = tunnel.isEnabled ? Models::TunnelStatus::active : Models::TunnelStatus::inactive;
    }
    Publish();
}

void FakeTunnel::Disconnect(const std::string &id) {
    for (auto &tunnel : tunnels_) {
        if (tunnel.id != id) continue;
        tunnel.isEnabled = false;
        tunnel.status.value = Models::TunnelStatus::inactive;
    }
    Publish();
}

void FakeTunnel::Remove(const std::string &id) {
    tunnels_.erase(std::remove_if(tunnels_.begin(), tunnels_.end(), [&](const auto &t) {
        return t.id == id;
    }), tunnels_.end());
    Publish();
}
}
