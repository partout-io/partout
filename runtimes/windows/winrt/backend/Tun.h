// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include "ReceiveQueue.h"
#include <winrt/Windows.Networking.Vpn.h>
#include <atomic>
#include <mutex>

namespace Partout {
// The controller publishes the current TUN under the delivery lock.
// Writers use a separate gate so flushing can reenter Encapsulate.
class Tun final {
    struct State final {
        winrt::Windows::Networking::Vpn::VpnChannel channel;
        std::mutex receive_mutex;
        std::mutex write_mutex;
        Tun *tun = nullptr;

        explicit State(winrt::Windows::Networking::Vpn::VpnChannel const &value) : channel(value) {}
    };
    friend class TunnelController;

public:
    explicit Tun(State &state);
    ~Tun() noexcept;
    Tun(const Tun &) = delete;
    Tun &operator=(const Tun &) = delete;

    HANDLE Handle() const noexcept {
        return queue_.Handle();
    }

    int Read(uint8_t *bytes, size_t capacity) noexcept {
        return queue_.Read(bytes, capacity);
    }

    int Write(const uint8_t *bytes, size_t length) noexcept;

private:
    State &state_;
    ReceiveQueue queue_;
    std::atomic_bool stopped_{false};
};
} // namespace Partout
