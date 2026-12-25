// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include "ReceiveQueue.h"

namespace Partout::WinRT {
class Channel;

class Tun final {
public:
    explicit Tun(Channel &channel) : channel_(channel) {}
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
    Channel &channel_;
    ReceiveQueue queue_;
};
} // namespace Partout::WinRT
