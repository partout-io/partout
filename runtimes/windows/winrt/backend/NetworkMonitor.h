// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once

#include <winrt/Windows.Networking.Connectivity.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace Partout::WinRT {
class NetworkMonitor final {
public:
    // Adapter identity matters even when reachability remains true during a handoff.
    struct Path {
        winrt::guid adapter{};
        uint32_t interface_index = 0;
        bool initialized = false;

        bool Update(winrt::guid id, uint32_t index);
    };

    // Prefer Internet access, then compare default-route costs within each level.
    struct Preference {
        uint32_t connectivity = 0;
        std::optional<uint64_t> metric;

        bool IsBetterThan(const Preference &other) const;
    };

    // A missing preference excludes an unusable profile from selection.
    static std::optional<size_t> SelectPhysical(
        size_t count, const std::function<std::optional<Preference>(size_t)> &preference
    );
    static winrt::Windows::Networking::Connectivity::ConnectionProfile PhysicalProfile();
    static bool InterfaceFamilies(uint32_t index, uint32_t *ipv4, uint32_t *ipv6) noexcept;

    NetworkMonitor();
    ~NetworkMonitor();

    // Callback arguments are (interface_index, path_changed). Zero means offline. The initial snapshot
    // reports path_changed=false; duplicate snapshots do not invoke the callback.
    void Start(std::function<void(uint32_t, bool)> notify);
    void Stop();

private:
    struct State;
    std::shared_ptr<State> state_;
    winrt::Windows::Networking::Connectivity::NetworkInformation::NetworkStatusChanged_revoker
        registration_;
};
} // namespace Partout::WinRT
