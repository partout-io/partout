// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/WinRTTunnelStrategy.h>
#include <cassert>
#include <cstdint>
#include <limits>
#include <system_error>

namespace {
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
    winrt::init_apartment();
    TestNamesEqual();
    TestReadConnectionStatus();
    TestInterfaceEnvironment();
    TestDecodeId();
}
