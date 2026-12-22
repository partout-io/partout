// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/WinRTTunnelStrategy.h>
#include <partout/tunnel/Tunnel.h>
#include <cassert>
#include <cstdint>
#include <limits>
#include <system_error>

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
    Partout::WinRTTunnelStrategy strategy("https://localhost", "tests");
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

void TestStrategyValidation() {
    Partout::WinRTTunnelStrategy strategy("https://localhost", "tests");
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    auto duplicate = profile;
    duplicate.id = "b";
    duplicate.name = "office";
    Partout::Tunnel tunnel(std::make_unique<Partout::WinRTTunnelStrategy>("https://localhost", "tests"));
    ExpectError({Code::conflict}, [&] { tunnel.Validate(duplicate, {profile}); });
    auto renamed = profile;
    renamed.name = "OFFICE";
    tunnel.Validate(renamed, {profile});
    renamed.name = "Home";
    tunnel.Validate(renamed, {profile, duplicate});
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

void TestNamesEqual() {
    assert(Partout::WinRTTunnelStrategy::NamesEqual(L"Office", L"Office"));
    assert(Partout::WinRTTunnelStrategy::NamesEqual(L"Office", L"office"));
    assert(Partout::WinRTTunnelStrategy::NamesEqual(L"office", L"OFFICE"));
    assert(Partout::WinRTTunnelStrategy::NamesEqual(L"B\u00fcro", L"B\u00dcRO"));
    assert(!Partout::WinRTTunnelStrategy::NamesEqual(L"Office", L"Home"));
    assert(!Partout::WinRTTunnelStrategy::NamesEqual(L"Office", L"Office 2"));
}

void TestReadConnectionStatus() {
    using Status = winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus;
    std::optional<Partout::PartoutError> error;
    auto status = Partout::WinRTTunnelStrategy::ReadConnectionStatus([]() -> Status {
        throw winrt::hresult_error(E_HANDLE);
    }, error
    );
    assert(!status && error && error->Code().value == Partout::Models::PartoutErrorCode::ioFailure && error->reason);
    status = Partout::WinRTTunnelStrategy::ReadConnectionStatus([] {
        return Status::Connected;
    }, error
    );
    assert(status == Status::Connected && !error);
    status = Partout::WinRTTunnelStrategy::ReadConnectionStatus([]() -> Status {
        throw winrt::hresult_error(E_ACCESSDENIED);
    }, error
    );
    assert(!status && error && error->Code().value == Partout::Models::PartoutErrorCode::ioFailure && error->reason);
    try {
        std::rethrow_exception(error->reason);
    } catch (const std::system_error &permission) {
        assert(permission.code() == std::errc::permission_denied);
        try {
            std::rethrow_if_nested(permission);
            assert(false);
        } catch (const winrt::hresult_error &native) {
            assert(native.code() == E_ACCESSDENIED);
        }
    }
    for (const auto code : {E_ABORT, HRESULT_FROM_WIN32(ERROR_CANCELLED), HRESULT_FROM_WIN32(ERROR_TIMEOUT)}) {
        status = Partout::WinRTTunnelStrategy::ReadConnectionStatus([&]() -> Status {
            throw winrt::hresult_error(code, L"PRIVATE_SECRET");
        }, error);
        assert(!status && error);
        const auto expected = code == HRESULT_FROM_WIN32(ERROR_TIMEOUT)
            ? Partout::Models::PartoutErrorCode::timeout : Partout::Models::PartoutErrorCode::operationCancelled;
        assert(error->Code().value == expected);
        assert(std::string(error->what()).find("PRIVATE_SECRET") == std::string::npos);
    }
}

void TestInterfaceEnvironment() {
    MIB_IF_ROW2 row{};
    row.Type = IF_TYPE_PPP;
    row.OperStatus = IfOperStatusUp;
    row.InOctets = 5ULL * 1024 * 1024 * 1024;
    row.OutOctets = 7ULL * 1024 * 1024 * 1024;
    auto environment = Partout::WinRTTunnelStrategy::InterfaceEnvironment(row);
    assert(environment && environment->dataCount.received == static_cast<std::int64_t>(row.InOctets));
    assert(environment->dataCount.sent == static_cast<std::int64_t>(row.OutOctets));
    row.InOctets = 0;
    row.OutOctets = 0;
    environment = Partout::WinRTTunnelStrategy::InterfaceEnvironment(row);
    assert(environment && environment->dataCount.received == 0 && environment->dataCount.sent == 0);
    row.Type = IF_TYPE_ETHERNET_CSMACD;
    assert(!Partout::WinRTTunnelStrategy::InterfaceEnvironment(row));
    row.Type = IF_TYPE_TUNNEL;
    assert(Partout::WinRTTunnelStrategy::InterfaceEnvironment(row));
    row.OperStatus = IfOperStatusDown;
    assert(!Partout::WinRTTunnelStrategy::InterfaceEnvironment(row));
    row.OperStatus = IfOperStatusUp;
    row.InOctets = std::numeric_limits<ULONG64>::max();
    assert(!Partout::WinRTTunnelStrategy::InterfaceEnvironment(row));
}

void TestDecodeId() {
    using Partout::WinRTTunnelStrategy;
    assert(WinRTTunnelStrategy::DecodeId(L"<PartoutProfile id='stable-id'/>") == "stable-id");
    assert(WinRTTunnelStrategy::DecodeId(
        L"<PartoutProfile id='a&amp;b'><Metadata id='ignored'/>text</PartoutProfile>"
    ) == "a&b");
    assert(!WinRTTunnelStrategy::DecodeId(L"malformed"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<PartoutProfile/>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<PartoutProfile id=''/>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<PartoutProfile id='   '/>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<PartoutProfile id='broken>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<Other id='x'/>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<PartoutProfile><Metadata id='x'/></PartoutProfile>"));
    assert(!WinRTTunnelStrategy::DecodeId(L"<!DOCTYPE x><PartoutProfile id='x'/>"));
}
}

int main() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    TestProfileChanges();
    TestStrategyValidation();
    TestNamesEqual();
    TestReadConnectionStatus();
    TestInterfaceEnvironment();
    TestDecodeId();
}
