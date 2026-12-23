// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace Partout {
class Channel;

class Tun final {
public:
    explicit Tun(Channel &channel);
    ~Tun() noexcept;
    Tun(const Tun &) = delete;
    Tun &operator=(const Tun &) = delete;

    void Push(const uint8_t *bytes, size_t length);
    HANDLE Handle() const noexcept;
    int Read(uint8_t *bytes, size_t capacity) noexcept;
    int Write(const uint8_t *bytes, size_t length) noexcept;

private:
    class ReceiveQueue;
    Channel &channel_;
    std::unique_ptr<ReceiveQueue> queue_;
};
} // namespace Partout
