// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include "shared/Coder.h"
#include <functional>
#include <partout/frontend/BaseTunnel.h>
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

void TestProfileChanges() {
    // The test runs in an STA. VPN management requires an MTA, so native
    // writes fail before any Windows VPN registrations can be changed.
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "OFFICE";
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first}); });
    ExpectError({Code::conflict}, [&] { backend.Save(second); });

    // A failed Windows write must still leave the latest persisted name
    // reserved. Renaming or removing its owner releases the previous name.
    first.name = "Home";
    ExpectError({Code::ioFailure}, [&] { backend.Save(first); });
    ExpectError({Code::ioFailure}, [&] { backend.Save(second); });
    second.name = "HOME";
    ExpectError({Code::conflict}, [&] { backend.Save(second); });
    ExpectError({Code::ioFailure}, [&] { backend.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { backend.Save(second); });
}

void TestRemovalAfterFailedSave() {
    Partout::WinRT::Tunnel tunnel("https://localhost", "tests");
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
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "Home";
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first, second}); });

    // A snapshot can swap names even though individual saves would conflict.
    std::swap(first.name, second.name);
    ExpectError({Code::conflict}, [&] { backend.Save(first); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first, second}); });
    auto duplicate = second;
    duplicate.name = "HOME";
    ExpectError({Code::conflict}, [&] { backend.Save(duplicate); });

    // Only the explicit deletion should survive an empty snapshot.
    ExpectError({Code::ioFailure}, [&] { backend.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({}); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first}); });
    backend.Prepare({});
}

void TestTunnelValidation() {
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    auto duplicate = profile;
    duplicate.id = "b";
    duplicate.name = "office";
    Partout::WinRT::Tunnel tunnel("https://localhost", "tests");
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
    ExpectError({Code::conflict}, [&] { backend.Prepare({profile, duplicate}); });
    backend.Prepare({});
    ExpectError({Code::invalidField}, [&] { backend.Save({}); });
    ExpectError({Code::invalidField}, [&] { backend.Remove("  "); });
    ExpectError({Code::invalidField}, [&] { backend.Disconnect(""); });
    backend.Cancel();
    ExpectError({Code::operationCancelled}, [&] { backend.Prepare({}); });
    ExpectError({Code::operationCancelled}, [&] { backend.Save(profile); });
    ExpectError({Code::operationCancelled}, [&] { backend.Fetch(); });
    ExpectError({Code::operationCancelled}, [&] { backend.Connect(profile); });
    ExpectError({Code::operationCancelled}, [&] { backend.Connect(profile, Partout::TunnelCredentials{}); });
    ExpectError({Code::operationCancelled}, [&] { backend.Disconnect(profile.id); });
    ExpectError({Code::operationCancelled}, [&] { backend.Remove(profile.id); });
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
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    TestProfileChanges();
    TestRemovalAfterFailedSave();
    TestSnapshotReload();
    TestTunnelValidation();
    TestProfileCoder();
}
