// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/PartoutError.h>

namespace Partout::WinRT {
PartoutError FromException(std::exception_ptr reason);
}
