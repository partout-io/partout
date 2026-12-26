// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <ws2tcpip.h>
#include "Platform.h"
#include <appmodel.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <roapi.h>
#include <limits>

namespace Partout::WinRT {
void EnsureMultithreadedApartment() {
    // Activation factories on daemon and Go threads outlive individual sessions.
    static const auto apartment = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        winrt::check_hresult(CoIncrementMTAUsage(&cookie));
        return cookie;
    }();
    (void)apartment;
}

Apartment::Apartment(bool allow_sta) {
    EnsureMultithreadedApartment();
    const auto hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (allow_sta && hr == RPC_E_CHANGED_MODE) return;
    winrt::check_hresult(hr);
    initialized_ = true;
}

Apartment::~Apartment() {
    if (initialized_) RoUninitialize();
}

winrt::hstring PackageFamily() {
    wchar_t buffer[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = ARRAYSIZE(buffer);
    winrt::check_win32(GetCurrentPackageFamilyName(&length, buffer));
    return winrt::hstring(buffer);
}

std::optional<Partout::Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const winrt::hstring &name) {
    MIB_IF_ROW2 row{};
    if (ConvertInterfaceAliasToLuid(name.c_str(), &row.InterfaceLuid) != NO_ERROR || GetIfEntry2(&row) != NO_ERROR) return {};
    if (row.OperStatus != IfOperStatusUp || (row.Type != IF_TYPE_PPP && row.Type != IF_TYPE_TUNNEL)) return {};
    constexpr auto limit = static_cast<ULONG64>(std::numeric_limits<int64_t>::max());
    if (row.InOctets > limit || row.OutOctets > limit) return {};
    Partout::Models::TunnelSnapshotEnvironment result{};
    result.connectionStatus.value = Partout::Models::ConnectionStatus::connected;
    result.dataCount.sent = static_cast<int64_t>(row.OutOctets);
    result.dataCount.received = static_cast<int64_t>(row.InOctets);
    return result;
}
} // namespace Partout::WinRT
