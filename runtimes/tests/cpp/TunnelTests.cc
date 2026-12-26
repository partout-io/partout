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
    tunnel.Prepare({first, second});
    tunnel.Connect(first);
    tunnel.Save(first);
    const auto active = tunnel.Fetch();
    assert(active.size() == 2 && active.front().id == first.id);
    assert(active.front().isEnabled && active.front().status.value == Status::active);
    tunnel.Connect(second);
    const auto switched = tunnel.Fetch();
    assert(!switched.front().isEnabled && switched.front().status.value == Status::inactive);
    assert(switched.back().isEnabled && switched.back().status.value == Status::active);
    assert(!tunnel.PendingProfile());
    tunnel.Disconnect(second.id);
    assert(tunnel.Fetch().back().status.value == Status::inactive);
    tunnel.Remove(first.id);
    tunnel.Remove(second.id);
    tunnel.Disconnect(first.id);
    assert(tunnel.Fetch().empty());
    tunnel.Cancel();
    try {
        tunnel.Fetch();
        assert(false);
    } catch (const PartoutError &error) {
        assert(error.Code().value == Models::PartoutErrorCode::operationCancelled);
    }
}
