// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include "ReceiveQueue.h"
#include <winrt/Windows.Networking.Vpn.h>
#include <memory>
#include <mutex>

namespace Partout {
class Tun final {
public:
    class State final {
    public:
        explicit State(winrt::Windows::Networking::Vpn::VpnChannel const &value) : channel(value) {}

        // Flush can reenter Encapsulate. Each side reads under its own lock,
        // and switching queues drains writers without holding either lock across Stop.
        std::shared_ptr<ReceiveQueue> CurrentQueue() {
            std::lock_guard lock(receive_mutex_);
            return queue_.lock();
        }

        void SetQueue(const std::shared_ptr<ReceiveQueue> &queue) {
            std::scoped_lock lock(write_mutex_, receive_mutex_);
            queue_ = queue;
        }

        winrt::Windows::Networking::Vpn::VpnChannel channel;

    private:
        friend class Tun;
        std::mutex receive_mutex_;
        std::mutex write_mutex_;
        std::weak_ptr<ReceiveQueue> queue_;
    };

    explicit Tun(State &state) : state_(state) {}
    Tun(const Tun &) = delete;
    Tun &operator=(const Tun &) = delete;

    void Activate() {
        state_.SetQueue(queue_);
    }

    HANDLE Handle() const noexcept {
        return queue_->Handle();
    }

    int Read(uint8_t *bytes, size_t capacity) noexcept {
        return queue_->Read(bytes, capacity);
    }

    int Write(const uint8_t *bytes, size_t length) noexcept;

private:
    State &state_;
    const std::shared_ptr<ReceiveQueue> queue_ = std::make_shared<ReceiveQueue>();
};
} // namespace Partout
