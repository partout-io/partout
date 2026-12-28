// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "backend/SessionRegistry.h"
#include <partout/shared/ProfileExtensions.h>
#include <winrt/base.h>
#include <cassert>
#include <chrono>
#include <functional>
#include <future>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Status = Partout::Models::ConnectionStatus;

using Registry = Partout::WinRT::SessionRegistry;

using Partout::WinRT::Session;
const Partout::WinRT::SessionConfig config{.store = Partout::WinRT::PersistentStore("tests")};

std::shared_ptr<Session> RunningSession(Registry &registry, uint32_t id) {
    auto session = std::make_shared<Session>(registry, config, id, nullptr);
    session->OnStatus({Status::connected});
    session->WaitForStartup(0ms);
    return session;
}

struct StopFixture final {
    std::function<void()> on_stop;
    Registry registry{[this](Session &session) {
        if (&session == first.get()) on_stop();
    }};
    const Registry::Handle first = RunningSession(registry, 1);

    ~StopFixture() { registry.Shutdown(); }
};

void TestStartupFailure() {
    using Code = Partout::Models::PartoutErrorCode;
    for (const bool retry : {false, true}) {
        Registry registry;
        Session session(registry, config, 1, nullptr);
        session.OnStatus({Status::disconnected});
        session.CheckStarting();
        session.OnStatus({Status::connecting});
        session.OnLastError("dnsFailure");
        if (retry) session.OnStatus({Status::connecting});
        session.OnStatus({Status::disconnected});
        try {
            session.WaitForStartup(0ms);
            assert(false);
        } catch (...) {
            const auto error = session.AbortStartup(std::current_exception());
            assert(error.Code().value == (retry ? Code::linkNotActive : Code::dnsFailure));
        }
    }
}

void TestConnectionRequired() {
    using namespace Partout::Models;
    TaggedProfile profile{};
    assert(!Partout::Profile::HasActiveConnection(profile));
    TaggedModuleDns dns{};
    dns.value.id = "dns";
    profile.modules.emplace_back(dns);
    profile.activeModulesIds = {"dns"};
    assert(!Partout::Profile::HasActiveConnection(profile));
    TaggedModuleOpenVpn openvpn{};
    openvpn.value.id = "openvpn";
    TaggedModuleWireGuard wireguard{};
    wireguard.value.id = "wireguard";
    profile.modules.emplace_back(openvpn);
    profile.modules.emplace_back(wireguard);
    assert(!Partout::Profile::HasActiveConnection(profile));
    profile.activeModulesIds = {"dns", "openvpn"};
    assert(Partout::Profile::HasActiveConnection(profile));
    profile.activeModulesIds = {"wireguard"};
    assert(Partout::Profile::HasActiveConnection(profile));
}

void TestActorCancellation() {
    StopFixture fixture;
    auto &registry = fixture.registry;
    const auto &first = fixture.first;
    auto other = RunningSession(registry, 2);
    assert(registry.Insert(first));
    assert(registry.Insert(other));
    assert(registry.ClaimProfile(first, "A"));
    assert(registry.ClaimProfile(other, "B"));
    const auto actor = std::this_thread::get_id();
    std::promise<void> draining;
    std::promise<void> resume;
    fixture.on_stop = [&] {
        assert(std::this_thread::get_id() != actor);
        assert(registry.Disconnect(1) == first);
        draining.set_value();
        resume.get_future().wait();
    };
    registry.Cancel(*first);
    draining.get_future().wait();
    registry.Cancel(*first);
    assert(!registry.Insert(RunningSession(registry, 1)));
    assert(registry.Find(2) == other && !other->WaitForClose(0ms));
    resume.set_value();
    // No OS Disconnect is required to free the slot and the profile.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (registry.Find(1) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    assert(!registry.Find(1));
    auto next = RunningSession(registry, 1);
    assert(registry.Insert(next));
    assert(registry.ClaimProfile(next, "A"));
    registry.Cancel(*first);
    assert(!next->WaitForClose(0ms));
    registry.Cancel(*next);
    registry.Cancel(*other);
    registry.Shutdown();
    assert(next->WaitForClose(0ms) && other->WaitForClose(0ms));
}

void TestIndependentChannels() {
    StopFixture fixture;
    auto &registry = fixture.registry;
    const auto &first = fixture.first;
    auto second = RunningSession(registry, 2);
    assert(registry.Insert(first));
    assert(registry.ClaimProfile(first, "A"));
    assert(registry.Insert(second));
    assert(!registry.ClaimProfile(second, "A"));
    assert(registry.ClaimProfile(second, "B"));
    // Reentrant Stop must see the old slot, never a half-installed replacement.
    fixture.on_stop = [&] {
        assert(registry.Disconnect(1) == first);
        assert(registry.Find(1) == first);
        assert(registry.Find(2) == second);
    };
    auto replacement = std::make_shared<Session>(registry, config, 1, nullptr);
    assert(registry.Insert(replacement));
    assert(!registry.ClaimProfile(replacement, "B"));
    registry.Remove(replacement);
    assert(first->IsRunning() && registry.Find(1) == first);
    assert(registry.Insert(replacement));
    assert(registry.ClaimProfile(replacement, "A"));
    assert(first->WaitForClose(0ms) && !second->WaitForClose(0ms) && !replacement->WaitForClose(0ms));
    replacement->OnStatus({Status::connected});
    replacement->WaitForStartup(0ms);
    registry.Remove(first);
    assert(registry.Find(1) == replacement);
    registry.Disconnect(2);
    registry.Disconnect(2);
    assert(!registry.Find(2) && second->WaitForClose(0ms) && !replacement->WaitForClose(0ms));
    registry.Shutdown();
    assert(replacement->WaitForClose(0ms) && !registry.Find(1));
    assert(!registry.Insert(RunningSession(registry, 3)));
}

void TestCancelDuringStartup() {
    Registry registry;
    auto first = std::make_shared<Session>(registry, config, 1, nullptr);
    assert(registry.Insert(first));
    assert(registry.ClaimProfile(first, "A"));
    assert(!registry.Insert(RunningSession(registry, 1)));
    auto next = RunningSession(registry, 2);
    assert(!first->WaitForClose(0ms));
    std::thread cancel([&] { registry.Disconnect(1); });
    cancel.join();
    assert(first->WaitForClose(0ms) && registry.Find(1) == first);
    assert(registry.Insert(next));
    assert(!registry.ClaimProfile(next, "A"));
    // The connecting thread removes its own reservation after draining callbacks.
    registry.Remove(first);
    assert(registry.ClaimProfile(next, "A"));
    registry.Shutdown();
}

void TestCancelDuringReplacement() {
    StopFixture fixture;
    auto &registry = fixture.registry;
    const auto &first = fixture.first;
    auto next = std::make_shared<Session>(registry, config, 1, nullptr);
    assert(registry.Insert(first));
    assert(registry.ClaimProfile(first, "A"));
    assert(registry.Insert(next));
    registry.Remove(next); // Malformed XML, before ClaimProfile.
    assert(first->IsRunning() && registry.Find(1) == first);
    assert(registry.Insert(next));
    assert(registry.Disconnect(1) == next);
    try {
        registry.ClaimProfile(next, "A");
        assert(false);
    } catch (const winrt::hresult_canceled &) {}
    registry.Remove(next);
    assert(first->IsRunning() && registry.Find(1) == first);
    next = std::make_shared<Session>(registry, config, 1, nullptr);
    fixture.on_stop = [&] {
        // Stop reenters on the retiring thread, while a different thread
        // cancels the new attempt before the old daemon has drained.
        assert(registry.Disconnect(1) == first);
        assert(!next->WaitForClose(0ms));
        std::thread cancel([&] {
            assert(registry.Disconnect(1) == next);
            assert(registry.Disconnect(1) == next);
        });
        cancel.join();
        assert(registry.Find(1) == first);
        assert(!registry.Insert(RunningSession(registry, 1)));
        auto other = RunningSession(registry, 2);
        assert(registry.Insert(other));
        assert(!registry.ClaimProfile(other, "A"));
        assert(!registry.ClaimProfile(other, "C"));
        assert(registry.ClaimProfile(other, "B"));
    };
    assert(registry.Insert(next));
    assert(registry.ClaimProfile(next, "C"));
    assert(next->WaitForClose(0ms) && registry.Find(1) == next);
    try {
        next->CheckStarting();
        assert(false);
    } catch (const winrt::hresult_canceled &) {}
    registry.Remove(next);
    auto retry = RunningSession(registry, 1);
    assert(registry.Insert(retry));
    assert(registry.ClaimProfile(retry, "A"));
    registry.Shutdown();
}

void TestConcurrentTeardown() {
    StopFixture fixture;
    auto &registry = fixture.registry;
    const auto &first = fixture.first;
    std::promise<void> stopping;
    std::promise<void> resume;
    fixture.on_stop = [&] {
        stopping.set_value();
        resume.get_future().wait();
    };
    assert(registry.Insert(first));
    assert(registry.ClaimProfile(first, "A"));
    std::thread stop([&] { registry.Disconnect(1); });
    stopping.get_future().wait();
    auto second = RunningSession(registry, 2);
    assert(!registry.Insert(RunningSession(registry, 1)));
    assert(registry.Insert(second));
    assert(!registry.ClaimProfile(second, "A"));
    assert(registry.ClaimProfile(second, "B"));
    resume.set_value();
    stop.join();
    assert(!registry.Find(1) && registry.Find(2) == second);
    registry.Shutdown();
}
} // namespace

int main() {
    TestStartupFailure();
    TestConnectionRequired();
    TestActorCancellation();
    TestIndependentChannels();
    TestCancelDuringStartup();
    TestCancelDuringReplacement();
    TestConcurrentTeardown();
}
