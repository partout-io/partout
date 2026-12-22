// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/Export.h>
#include <optional>
#include <string>
#include <winrt/base.h>

namespace Partout::WinRT::ProfileConfiguration {
// Windows delivers the saved CustomConfiguration to the plugin as CustomField.
PARTOUT_RUNTIME_API winrt::hstring EncodeId(const std::string &id);
PARTOUT_RUNTIME_API std::optional<std::string> DecodeId(const winrt::hstring &configuration);
}
