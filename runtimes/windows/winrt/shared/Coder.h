// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <winrt/Windows.Networking.Vpn.h>
#include <partout/models/TunnelStatus.h>
#include <optional>
#include <string>

namespace Partout::WinRT::Coder {
Models::TunnelStatus::eTunnelStatus DecodeStatus(winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus status);
winrt::hstring EncodeId(const std::string &id);
std::optional<std::string> DecodeId(const winrt::hstring &configuration);
} // namespace Partout::WinRT::Coder
