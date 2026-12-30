// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include "Tun.h"
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <atomic>
#include <memory>
#include <mutex>

namespace Partout::WinRT {
class LoopbackSignal;
class NetworkSettings;

class Channel final {
public:
    static bool IsMarker(winrt::Windows::Networking::Vpn::VpnPacketBuffer const &packet);

    explicit Channel(winrt::Windows::Networking::Vpn::VpnChannel const &channel);
    ~Channel();
    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;

    void Start(const NetworkSettings &settings);
    std::unique_ptr<Tun> MakeTun();
    void Encapsulate(winrt::Windows::Networking::Vpn::VpnPacketBufferList const &packets);

    void SetInterfaceIndex(uint32_t index) noexcept {
        interface_index_.store(index);
    }

    bool PhysicalInterfaces(uint32_t *ipv4, uint32_t *ipv6) const noexcept;

private:
    friend class Tun;
    friend struct ChannelTests;
    struct Writer;

    void AssociateTransport();
    void Detach(const Tun *expected = nullptr) noexcept;
    void ReplaceTunLocked(Tun *tun) noexcept;
    int Write(const Tun &source, const uint8_t *bytes, size_t length) noexcept;

    winrt::Windows::Networking::Vpn::VpnChannel vpn_channel_;
    // WireGuard can reopen its sockets on a worker thread during a handoff.
    std::atomic<uint32_t> interface_index_{0};
    // Either lock protects a read of tun_. Replacement drains both packet paths.
    std::mutex receive_mutex_;
    std::shared_ptr<Writer> writer_;
    Tun *tun_ = nullptr;
    std::shared_ptr<LoopbackSignal> signal_;
    winrt::Windows::Networking::Sockets::DatagramSocket signal_transport_{nullptr};
    bool started_ = false;
};
} // namespace Partout::WinRT
