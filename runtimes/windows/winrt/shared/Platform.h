// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <optional>
#include <winrt/base.h>

namespace Partout::WinRT {
void EnsureMultithreadedApartment();

class Apartment final {
public:
    explicit Apartment(bool allow_sta = false);
    ~Apartment();
    Apartment(const Apartment &) = delete;
    Apartment &operator=(const Apartment &) = delete;
private:
    bool initialized_ = false;
};

winrt::hstring PackageFamily();
std::optional<Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const winrt::hstring &name);
} // namespace Partout::WinRT
