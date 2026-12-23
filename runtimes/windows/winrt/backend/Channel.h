// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include "Tun.h"
#include <partout/models/TunnelControllerOptions.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <atomic>
#include <memory>
#include <mutex>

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
    friend class Tun;
    friend struct ChannelTests;
    struct Writer;

    void AssociateTransport();
    void Attach(Tun &tun) noexcept;
    void Detach(const Tun *expected = nullptr) noexcept;
    void ReplaceTunLocked(Tun *tun) noexcept;
    int Write(const Tun &source, const uint8_t *bytes, size_t length) noexcept;

    winrt::Windows::Networking::Vpn::VpnChannel vpn_channel_;
    // Either lock protects a read of tun_. Replacement drains both packet paths.
    std::mutex receive_mutex_;
    std::shared_ptr<Writer> writer_;
    Tun *tun_ = nullptr;
    std::shared_ptr<LoopbackSignal> signal_;
    winrt::Windows::Networking::Sockets::DatagramSocket signal_transport_{nullptr};
    std::shared_ptr<std::atomic_bool> started_;
};
} // namespace Partout
