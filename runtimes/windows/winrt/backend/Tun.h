// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include "ReceiveQueue.h"
#include <winrt/Windows.Networking.Vpn.h>
#include <mutex>

namespace Partout {
class Tun final {
public:
    struct State final {
        winrt::Windows::Networking::Vpn::VpnChannel channel;
        // Flush can reenter Encapsulate. Either lock protects a read of tun,
        // but changing it must drain both packet delivery and channel writes.
        std::mutex receive_mutex;
        std::mutex write_mutex;
        Tun *tun = nullptr;

        explicit State(winrt::Windows::Networking::Vpn::VpnChannel const &value) : channel(value) {}

        void SetTun(Tun *value) {
            std::scoped_lock lock(write_mutex, receive_mutex);
            tun = value;
        }
    };

    explicit Tun(State &state) : state_(state) {}
    ~Tun() noexcept;
    Tun(const Tun &) = delete;
    Tun &operator=(const Tun &) = delete;

    void Push(const uint8_t *bytes, size_t length) {
        queue_.Push(bytes, length);
    }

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
};
} // namespace Partout
