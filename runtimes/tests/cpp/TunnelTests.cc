// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/frontend/FakeTunnel.h>
#include <cassert>
#include <type_traits>

int main() {
    using namespace Partout;
    using Status = Models::TunnelStatus;
    static_assert(std::is_abstract_v<BaseTunnel>);
    FakeTunnel fake;
    BaseTunnel &tunnel = fake;
    Models::TaggedProfile first{}, second{};
    first.id = "first";
    second.id = "second";
    BaseTunnel::Observation latest;
    unsigned deliveries = 0;
    tunnel.Subscribe([&](std::optional<BaseTunnel::Observation> update) {
        latest = std::move(update.value());
        ++deliveries;
    });
    assert(deliveries == 1 && latest.snapshots.empty());
    tunnel.Prepare({first, second});
    assert(deliveries == 1 && latest.snapshots.empty());
    tunnel.Connect(first);
    assert(latest.snapshots.size() == 1 && latest.snapshots.front().id == first.id);
    tunnel.Save(second);
    tunnel.Save(first);
    const auto active = latest.snapshots;
    assert(active.size() == 2 && active.front().id == first.id);
    assert(active.front().isEnabled && active.front().status.value == Status::active);
    tunnel.Connect(second);
    const auto switched = latest.snapshots;
    assert(!switched.front().isEnabled && switched.front().status.value == Status::inactive);
    assert(switched.back().isEnabled && switched.back().status.value == Status::active);
    tunnel.Disconnect(second.id);
    assert(latest.snapshots.back().status.value == Status::inactive);
    tunnel.Remove(first.id);
    tunnel.Remove(second.id);
    tunnel.Disconnect(first.id);
    assert(latest.snapshots.empty());
    tunnel.Unsubscribe();
    tunnel.Save(first);
    assert(latest.snapshots.empty());
}
