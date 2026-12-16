// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <windows.h>
#include "Tun.h"
#include "Errors.h"
#include <partout/Log.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.Threading.h>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

constexpr int BatchSize = 16;
constexpr std::chrono::milliseconds AutoFlushInterval{5};

} // namespace

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

struct Tun::State::Writer final {
    std::mutex mutex;
    struct Stats final {
        uint64_t packets = 0;
        uint64_t flushed = 0;
        uint64_t threshold = 0;
        uint64_t timed = 0;
        uint64_t closing = 0;
        uint64_t recovery = 0;
        uint64_t failures = 0;

        void Report() const noexcept {
            const auto flushes = threshold + timed + closing + recovery;
            const auto average = flushes ? static_cast<double>(flushed) / flushes : 0.0;
            char message[512];
            std::snprintf(
                message, sizeof(message),
                "Partout::Tun: receive batch size=%d packets=%llu flushes=%llu packets/flush=%.2f "
                "threshold=%llu timer=%llu close=%llu recovery=%llu flush_failures=%llu pending=%llu",
                BatchSize, packets, flushes, average,
                threshold, timed, closing, recovery, failures, packets - flushed
            );
            OutputDebugStringA(message);
            OutputDebugStringA("\n");
            Log::AppendInfo("%s", message);
        }
    } stats;

    // Include empty buffers returned during recovery, but exclude them from packet totals.
    uint64_t pending_buffers = 0;
    Windows::System::Threading::ThreadPoolTimer timer{nullptr};

    DWORD flush_error = ERROR_SUCCESS;
    std::chrono::steady_clock::time_point retry_after{};

    void CancelTimer() noexcept {
        if (!timer) return;
        try {
            timer.Cancel();
        } catch (...) {
            Log::AppendError("Partout::Tun: timer cancellation failed: %s", WinRT::FromCurrentException().what());
        }
        timer = nullptr;
    }

    DWORD Flush(VpnChannel const &channel, uint64_t &count) noexcept {
        CancelTimer();
        try {
            channel.FlushVpnReceivePacketBuffers();
        } catch (...) {
            const auto error = static_cast<DWORD>(to_hresult().value);
            ++stats.failures;
            if (flush_error != error) {
                Log::AppendError("Partout::Tun: flush failed: HRESULT=0x%08x", static_cast<unsigned int>(error));
            }
            if (flush_error != ERROR_SUCCESS) {
                retry_after = std::chrono::steady_clock::now() + AutoFlushInterval;
            }
            flush_error = error;
            return error;
        }
        flush_error = ERROR_SUCCESS;
        retry_after = {};
        ++count;
        stats.flushed = stats.packets;
        pending_buffers = 0;
        return ERROR_SUCCESS;
    }

    DWORD Append(const std::shared_ptr<Writer> &self, VpnChannel const &channel) noexcept {
        ++stats.packets;
        if (++pending_buffers >= BatchSize) return Flush(channel, stats.threshold);
        if (timer) return ERROR_SUCCESS;
        try {
            timer = Windows::System::Threading::ThreadPoolTimer::CreateTimer(
                [weak = std::weak_ptr<Writer>{self}, channel](auto const &source) {
                    const auto writer = weak.lock();
                    if (!writer) return;
                    std::lock_guard lock(writer->mutex);
                    if (writer->timer != source) return;
                    writer->timer = nullptr;
                    writer->Flush(channel, writer->stats.timed);
                },
                AutoFlushInterval
            );
        } catch (...) {
            // The channel already owns the packet. Don't leave it without a deadline.
            return Flush(channel, stats.recovery);
        }
        return ERROR_SUCCESS;
    }

    void Replace(State &state, Tun *value) noexcept {
        const bool had_tun = state.tun != nullptr;
        // The caller holds mutex. Flush can reenter Encapsulate, so release receive_mutex first.
        {
            std::lock_guard lock(state.receive_mutex);
            state.tun = value;
        }
        if (pending_buffers) Flush(state.channel, stats.closing);
        pending_buffers = 0;
        flush_error = ERROR_SUCCESS;
        retry_after = {};
        if (had_tun) stats.Report();
        stats = {};
    }
};

Tun::State::State(VpnChannel const &value) : channel(value), writer(std::make_shared<Writer>()) {}

void Tun::State::SetTun(Tun *value) noexcept {
    std::lock_guard lock(writer->mutex);
    writer->Replace(*this, value);
}

Tun::~Tun() noexcept {
    std::lock_guard lock(state_.writer->mutex);
    // An older handle can outlive its replacement.
    if (state_.tun == this) state_.writer->Replace(state_, nullptr);
}

int Tun::Write(const uint8_t *bytes, size_t length) noexcept {
    if (!bytes || !length || length > INT_MAX) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    auto &writer = *state_.writer;
    std::lock_guard lock(writer.mutex);
    if (state_.tun != this) {
        SetLastError(ERROR_OPERATION_ABORTED);
        return -1;
    }
    const auto &channel = state_.channel;
    // A failed flush leaves the batch pending without a timer. Retry only on demand.
    if (writer.flush_error != ERROR_SUCCESS) {
        const auto error = std::chrono::steady_clock::now() < writer.retry_after
            ? writer.flush_error
            : writer.Flush(channel, writer.stats.recovery);
        if (error != ERROR_SUCCESS) {
            SetLastError(error);
            return -1;
        }
    }
    VpnPacketBuffer packet{nullptr};
    try {
        packet = channel.GetVpnReceivePacketBuffer();
        const auto buffer = packet.Buffer();
        if (length > buffer.Capacity()) throw hresult_invalid_argument();
        memcpy(buffer.data(), bytes, length);
        buffer.Length(static_cast<uint32_t>(length));
        channel.AppendVpnReceivePacketBuffer(packet);
        packet = nullptr; // Ownership returned to the channel.
    } catch (...) {
        const auto error = to_hresult().value;
        Log::AppendError(
            "Partout::Tun: write failed: HRESULT=0x%08x, length=%zu",
            static_cast<unsigned int>(error), length
        );
        // Return an unused pool buffer even if preparing the packet failed.
        if (packet) {
            try {
                packet.Buffer().Length(0);
                channel.AppendVpnReceivePacketBuffer(packet);
                ++writer.pending_buffers;
                writer.Flush(channel, writer.stats.recovery);
            } catch (...) {}
        }
        SetLastError(static_cast<DWORD>(error));
        return -1;
    }
    const auto error = writer.Append(state_.writer, channel);
    if (error != ERROR_SUCCESS) {
        SetLastError(error);
        return -1;
    }
    return static_cast<int>(length);
}

} // namespace Partout
