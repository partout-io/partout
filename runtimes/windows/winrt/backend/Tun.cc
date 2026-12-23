// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "Tun.h"
#include "Channel.h"

#include <partout.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <system_error>

namespace Partout {
// A manual-reset event stays signalled while the queue has packets.
class Tun::ReceiveQueue final {
public:
    ReceiveQueue() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        if (!event_) throw std::system_error(GetLastError(), std::system_category());
    }

    ~ReceiveQueue() {
        CloseHandle(event_);
    }

    HANDLE Handle() const {
        return event_;
    }

    void Push(const uint8_t *bytes, size_t size) {
        std::lock_guard lock(mutex_);
        if (!size || count_ == sizes_.size() || size > bytes_.size() - used_) return;
        sizes_[(head_ + count_) % sizes_.size()] = size;
        const auto offset = (start_ + used_) % bytes_.size();
        const auto first = (std::min)(size, bytes_.size() - offset);
        std::memcpy(bytes_.data() + offset, bytes, first);
        if (size > first) std::memcpy(bytes_.data(), bytes + first, size - first);
        used_ += size;
        if (++count_ == 1) SetEvent(event_);
    }

    int Read(uint8_t *bytes, size_t capacity) {
        std::lock_guard lock(mutex_);
        if (!count_) return PartoutIOWouldBlock;
        const auto size = sizes_[head_];
        if (capacity < size) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return -1;
        }
        const auto first = (std::min)(size, bytes_.size() - start_);
        std::memcpy(bytes, bytes_.data() + start_, first);
        if (size > first) std::memcpy(bytes + first, bytes_.data(), size - first);
        start_ = (start_ + size) % bytes_.size();
        used_ -= size;
        head_ = (head_ + 1) % sizes_.size();
        if (!--count_) ResetEvent(event_);
        return static_cast<int>(size);
    }

private:
    HANDLE event_;
    std::mutex mutex_;
    // Bound both bytes and packet count without allocating on delivery.
    std::array<uint8_t, 256 * 1024> bytes_;
    size_t start_ = 0;
    size_t used_ = 0;
    std::array<size_t, 128> sizes_;
    size_t head_ = 0;
    size_t count_ = 0;
};

Tun::Tun(Channel &channel) : channel_(channel), queue_(std::make_unique<ReceiveQueue>()) {}

Tun::~Tun() noexcept {
    channel_.Detach(this);
}

void Tun::Push(const uint8_t *bytes, size_t length) {
    queue_->Push(bytes, length);
}

HANDLE Tun::Handle() const noexcept {
    return queue_->Handle();
}

int Tun::Read(uint8_t *bytes, size_t capacity) noexcept {
    return queue_->Read(bytes, capacity);
}

int Tun::Write(const uint8_t *bytes, size_t length) noexcept {
    return channel_.Write(*this, bytes, length);
}
} // namespace Partout
