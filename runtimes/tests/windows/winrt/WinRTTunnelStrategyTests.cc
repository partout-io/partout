// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/WinRTTunnelStrategy.h>
#include <partout/tunnel/Tunnel.h>
#include <cassert>
#include <winrt/Windows.Foundation.h>

namespace {
using Code = Partout::Models::PartoutErrorCode;
const auto coder = Partout::WinRTTunnelStrategy::Coder::Default();

void ExpectError(Code code, const std::function<void()> &operation) {
    try {
        operation();
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == code.value);
    }
}

void TestProfileChanges() {
    // The test runs in an STA. VPN management requires an MTA, so native
    // writes fail before any Windows VPN registrations can be changed.
    Partout::WinRTTunnelStrategy strategy("https://localhost", "tests", coder);
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "OFFICE";
    ExpectError({Code::ioFailure}, [&] { strategy.Prepare({first}); });
    ExpectError({Code::conflict}, [&] { strategy.Save(second); });

    // A failed Windows write must still leave the latest persisted name
    // reserved. Renaming or removing its owner releases the previous name.
    first.name = "Home";
    ExpectError({Code::ioFailure}, [&] { strategy.Save(first); });
    ExpectError({Code::ioFailure}, [&] { strategy.Save(second); });
    second.name = "HOME";
    ExpectError({Code::conflict}, [&] { strategy.Save(second); });
    ExpectError({Code::ioFailure}, [&] { strategy.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { strategy.Save(second); });
}

void TestRemovalAfterFailedSave() {
    Partout::Tunnel tunnel(std::make_unique<Partout::WinRTTunnelStrategy>("https://localhost", "tests", coder));
    ExpectError({Code::invalidField}, [&] { tunnel.Remove(" "); });
    tunnel.Advance();
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    ExpectError({Code::ioFailure}, [&] { tunnel.Remove(profile.id); });

    // The failed save must no longer reserve the name, even when Fetch fails.
    profile.id = "b";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    // An empty snapshot drops B's save but should still retry A's deletion.
    ExpectError({Code::ioFailure}, [&] { tunnel.Prepare({}); });
    tunnel.Advance();
    profile.id = "a";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    tunnel.Advance();
}

void TestSnapshotReload() {
    Partout::WinRTTunnelStrategy strategy("https://localhost", "tests", coder);
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "Home";
    ExpectError({Code::ioFailure}, [&] { strategy.Prepare({first, second}); });

    // A snapshot can swap names even though individual saves would conflict.
    std::swap(first.name, second.name);
    ExpectError({Code::conflict}, [&] { strategy.Save(first); });
    ExpectError({Code::ioFailure}, [&] { strategy.Prepare({first, second}); });
    auto duplicate = second;
    duplicate.name = "HOME";
    ExpectError({Code::conflict}, [&] { strategy.Save(duplicate); });

    // Only the explicit deletion should survive an empty snapshot.
    ExpectError({Code::ioFailure}, [&] { strategy.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { strategy.Prepare({}); });
    ExpectError({Code::ioFailure}, [&] { strategy.Prepare({first}); });
    strategy.Prepare({});
}

void TestStrategyValidation() {
    Partout::WinRTTunnelStrategy strategy("https://localhost", "tests", coder);
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    auto duplicate = profile;
    duplicate.id = "b";
    duplicate.name = "office";
    Partout::Tunnel tunnel(std::make_unique<Partout::WinRTTunnelStrategy>("https://localhost", "tests", coder));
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
    duplicate.name = profile.name;
    tunnel.Cancel();
    ExpectError({Code::operationCancelled}, [&] { tunnel.Validate(renamed, {}); });
    ExpectError({Code::conflict}, [&] { strategy.Prepare({profile, duplicate}); });
    strategy.Prepare({});
    ExpectError({Code::invalidField}, [&] { strategy.Save({}); });
    ExpectError({Code::invalidField}, [&] { strategy.Remove("  "); });
    ExpectError({Code::invalidField}, [&] { strategy.Connect(""); });
    strategy.Cancel();
    ExpectError({Code::operationCancelled}, [&] { strategy.Prepare({}); });
    ExpectError({Code::operationCancelled}, [&] { strategy.Save(profile); });
    ExpectError({Code::operationCancelled}, [&] { strategy.Fetch(); });
    ExpectError({Code::operationCancelled}, [&] { strategy.Connect(profile.id); });
    ExpectError({Code::operationCancelled}, [&] { strategy.ConnectWithCredentials(profile.id, {}); });
    ExpectError({Code::operationCancelled}, [&] { strategy.Disconnect(profile.id); });
    ExpectError({Code::operationCancelled}, [&] { strategy.Remove(profile.id); });
}

void TestProfileCoder() {
    ExpectError({Code::invalidValue}, [] {
        Partout::WinRTTunnelStrategy strategy("https://localhost", "tests", {coder.encode, {}});
    });
    ExpectError({Code::invalidValue}, [] {
        Partout::WinRTTunnelStrategy strategy("https://localhost", "tests", {{}, coder.decode});
    });
    Partout::Models::TaggedProfile profile{};
    profile.id = "a&b<\"c\">";
    profile.name = "Not persisted";
    const auto xml = coder.encode(profile);
    assert(winrt::to_string(xml).find(profile.name) == std::string::npos);
    const auto decoded = coder.decode(xml);
    assert(decoded && decoded->id == profile.id && decoded->name.empty());
    const auto &DecodeId = coder.decode;
    assert(DecodeId(L"<PartoutProfile id='stable-id'/>").value().id == "stable-id");
    assert(DecodeId(
        L"<PartoutProfile id='a&amp;b'><Metadata id='ignored'/>text</PartoutProfile>"
    ).value().id == "a&b");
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
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    TestProfileChanges();
    TestRemovalAfterFailedSave();
    TestSnapshotReload();
    TestStrategyValidation();
    TestProfileCoder();
}
