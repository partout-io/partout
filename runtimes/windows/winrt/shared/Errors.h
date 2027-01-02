// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <winrt/base.h>

namespace Partout::WinRT {
PartoutError FromException(std::exception_ptr reason);

inline PartoutError FromCurrentException() {
    return FromException(std::current_exception());
}
}
