// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include "shared/Helpers.h"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <cassert>
#include <winrt/Windows.Foundation.h>

namespace {
using Code = Partout::Models::PartoutErrorCode;

void ExpectError(Code code, const std::function<void()> &operation) {
    try {
        operation();
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == code.value);
    }
}

// The STA deliberately prevents access to Windows VPN management. No test
// creates or modifies a real registration.
void TestSubscription() {
    Partout::WinRT::Tunnel backend(L"TestPackage_family", "Test VPN", "https://localhost", "tests", true);
    Partout::BaseTunnel &tunnel = backend;
    const auto caller = std::this_thread::get_id();
    unsigned deliveries = 0;
    tunnel.Subscribe([&](auto update) {
        if (std::this_thread::get_id() != caller) return;
        assert(!update);
        ++deliveries;
    });
    assert(deliveries == 1);

    Partout::Models::TaggedProfile profile{};
    profile.id = "id";
    profile.name = "Office";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    assert(deliveries == 2);
    ExpectError({Code::ioFailure}, [&] { tunnel.Remove(profile.id); });
    assert(deliveries == 3);
    tunnel.Prepare({profile});
    tunnel.Prepare({});
    assert(deliveries == 3);

    unsigned replacements = 0;
    tunnel.Subscribe([&](auto) {
        if (std::this_thread::get_id() != caller) return;
        ++replacements;
        throw std::runtime_error("subscriber failed");
    });
    assert(replacements == 1 && deliveries == 3);
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    assert(replacements == 2);
    tunnel.Unsubscribe();
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    assert(replacements == 2 && deliveries == 3);
}

void TestPolling() {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned deliveries = 0;
    Partout::WinRT::Tunnel tunnel(L"TestPackage_family", "Test VPN", "https://localhost", "tests");
    tunnel.Subscribe([&](auto) {
        std::lock_guard lock(mutex);
        ++deliveries;
        changed.notify_one();
    });
    {
        std::unique_lock lock(mutex);
        assert(changed.wait_for(lock, std::chrono::seconds(15), [&] { return deliveries >= 3; }));
    }
    tunnel.Unsubscribe();
    std::unique_lock lock(mutex);
    const auto stopped = deliveries;
    assert(!changed.wait_for(lock, std::chrono::milliseconds(1200), [&] { return deliveries != stopped; }));
}

void TestTunnelValidation() {
    ExpectError({Code::invalidValue}, [] {
        Partout::WinRT::Tunnel tunnel(L"TestPackage_family", "", "https://localhost", "tests");
    });
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    auto duplicate = profile;
    duplicate.id = "b";
    duplicate.name = "office";
    Partout::WinRT::Tunnel tunnel(L"TestPackage_family", "Test VPN", "https://localhost", "tests");
    ExpectError({Code::conflict}, [&] { tunnel.Validate(duplicate, {profile}); });
    auto renamed = profile;
    renamed.name = "OFFICE";
    tunnel.Validate(renamed, {profile});
    renamed.name = "Home";
    tunnel.Validate(renamed, {profile, duplicate});
    profile.name = "B\u00fcro";
    duplicate.name = "B\u00dcRO";
    ExpectError({Code::conflict}, [&] { tunnel.Validate(duplicate, {profile}); });
    duplicate.name = "B\u00fcro 2";
    tunnel.Validate(duplicate, {profile});
    ExpectError({Code::ioFailure}, [&] { tunnel.Connect(profile); });
    ExpectError({Code::ioFailure}, [&] { tunnel.Disconnect(profile.id); });
    ExpectError({Code::invalidField}, [&] { tunnel.Save({}); });
    ExpectError({Code::invalidField}, [&] { tunnel.Remove("  "); });
    ExpectError({Code::invalidField}, [&] { tunnel.Disconnect(""); });
}

void TestProfileCoder() {
    using Partout::WinRT::Coder::DecodeId;
    const std::string id = "a&b<\"c\">";
    assert(DecodeId(Partout::WinRT::Coder::EncodeId(id)) == id);
    assert(DecodeId(L"<PartoutProfile id='stable-id'/>").value() == "stable-id");
    assert(DecodeId(
        L"<PartoutProfile id='a&amp;b'><Metadata id='ignored'/>text</PartoutProfile>"
    ).value() == "a&b");
    assert(!DecodeId(L"malformed"));
    assert(!DecodeId(L"<PartoutProfile/>"));
    assert(!DecodeId(L"<PartoutProfile id=''/>"));
    assert(!DecodeId(L"<PartoutProfile id='   '/>"));
    assert(!DecodeId(L"<PartoutProfile id='broken>"));
    assert(!DecodeId(L"<Other id='x'/>"));
    assert(!DecodeId(L"<PartoutProfile><Metadata id='x'/></PartoutProfile>"));
    assert(!DecodeId(L"<!DOCTYPE x><PartoutProfile id='x'/>"));
}
}

int main() {
    static_assert(std::is_final_v<Partout::WinRT::Tunnel>);
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    TestSubscription();
    TestPolling();
    TestTunnelValidation();
    TestProfileCoder();
}
