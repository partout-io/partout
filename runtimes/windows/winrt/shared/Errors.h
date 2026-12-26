// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout::WinRT {
void CheckResult(winrt::Windows::Networking::Vpn::VpnManagementErrorStatus result);
PartoutError FromException(std::exception_ptr reason);

inline PartoutError FromCurrentException() {
    return FromException(std::current_exception());
}
}
