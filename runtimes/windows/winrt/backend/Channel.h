// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include "Tun.h"
#include <partout/models/TunnelControllerOptions.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <atomic>
#include <memory>

namespace Partout {
class LoopbackSignal;

class Channel final {
public:
    static bool IsMarker(winrt::Windows::Networking::Vpn::VpnPacketBuffer const &packet);

    explicit Channel(winrt::Windows::Networking::Vpn::VpnChannel const &channel);
    ~Channel();
    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;

    std::unique_ptr<Tun> Start(const char *info_json, const Models::TunnelControllerOptions &options);
    void StopAsync() noexcept;
    void Encapsulate(winrt::Windows::Networking::Vpn::VpnPacketBufferList const &packets);

private:
    void AssociateTransport();
    Tun::State state_;
    std::shared_ptr<LoopbackSignal> signal_;
    winrt::Windows::Networking::Sockets::DatagramSocket signal_transport_{nullptr};
    std::shared_ptr<std::atomic_bool> started_;
};
} // namespace Partout
