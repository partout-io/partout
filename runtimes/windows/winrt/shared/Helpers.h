// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <optional>
#include <string>
#include <winrt/base.h>

namespace Partout::WinRT {
class Apartment final {
public:
    static void EnsureMultithreaded();

    explicit Apartment(bool allow_sta = false);
    ~Apartment();
    Apartment(const Apartment &) = delete;
    Apartment &operator=(const Apartment &) = delete;
private:
    bool initialized_ = false;
};

inline constexpr char SelectedProfileIdKey[] = "selectedProfileId";
bool SameProfileName(const winrt::hstring &lhs, const winrt::hstring &rhs);
std::optional<Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const winrt::hstring &name);
} // namespace Partout::WinRT
