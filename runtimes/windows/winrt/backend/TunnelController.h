// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include "PersistentStore.h"
#include "Tun.h"
#include <winrt/Windows.Networking.Sockets.h>
#include "NetworkMonitor.h"
#include <partout/models/TunnelControllerOptions.h>
#include <memory>

namespace Partout {
class LoopbackSignal;

class TunnelController final {
public:
    static constexpr char LoopbackMarker = 'P';
    static constexpr auto LoopbackInterval = std::chrono::seconds(5);

    // Maximum wait to establish the transport required before tunnel startup.
    static constexpr auto TransportSetupTimeout = std::chrono::seconds(5);

    TunnelController(
        winrt::Windows::Networking::Vpn::VpnChannel const &channel,
        PersistentStore store,
        Models::TunnelControllerOptions controller_options,
        std::function<bool(const char *)> on_cancel
    );
    ~TunnelController();
    TunnelController(const TunnelController &) = delete;
    TunnelController &operator=(const TunnelController &) = delete;

    const PersistentStore &Store() const {
        return store_;
    }

    NetworkMonitor &Monitor() {
        return monitor_;
    }

    std::unique_ptr<Tun> Open(const char *info_json);
    void LogSnapshot(const char *json) const noexcept;
    void Cancel(const char *code) noexcept;
    void Close() noexcept;
    void Encapsulate(winrt::Windows::Networking::Vpn::VpnPacketBufferList const &packets);

private:
    void AssociateTransport();
    Models::TunnelControllerOptions controller_options_;
    PersistentStore store_;
    NetworkMonitor monitor_;
    Tun::State state_;
    std::shared_ptr<LoopbackSignal> signal_;
    winrt::Windows::Networking::Sockets::DatagramSocket signal_transport_{nullptr};
    std::function<bool(const char *)> on_cancel_;
    std::shared_ptr<std::atomic_bool> started_;
};
} // namespace Partout
