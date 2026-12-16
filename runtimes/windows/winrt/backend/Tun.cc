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
                PP_WINRT_BATCH_SIZE, packets, flushes, average,
                threshold, timed, closing, recovery, failures, packets - flushed
            );
            OutputDebugStringA(message);
            OutputDebugStringA("\n");
            Log::AppendInfo("%s", message);
        }
    } stats;

#if PP_WINRT_BATCH_SIZE > 0
    // Include empty buffers returned during recovery, but exclude them from packet totals.
    uint64_t pending_buffers = 0;

    void Flush(VpnChannel const &channel, uint64_t &count) {
        try {
            channel.FlushVpnReceivePacketBuffers();
            ++count;
            stats.flushed = stats.packets;
            pending_buffers = 0;
        } catch (...) {
            ++stats.failures;
#if PP_WINRT_BATCH_SIZE == 1
            throw;
#else
            Log::AppendError("Partout::Tun: flush failed: %s", WinRT::FromCurrentException().what());
#endif
        }
    }
#endif
#if PP_WINRT_BATCH_SIZE > 1
    Windows::System::Threading::ThreadPoolTimer timer{nullptr};

    void Start(const std::shared_ptr<Writer> &self, VpnChannel const &channel) {
        if (timer) return;
        timer = Windows::System::Threading::ThreadPoolTimer::CreatePeriodicTimer(
            [weak = std::weak_ptr<Writer>{self}, channel](auto const &source) {
                if (auto writer = weak.lock()) {
                    std::lock_guard lock(writer->mutex);
                    if (writer->timer == source && writer->pending_buffers) {
                        writer->Flush(channel, writer->stats.timed);
                    }
                }
            },
            std::chrono::milliseconds{5}
        );
    }
#endif

    void Replace(State &state, Tun *value) noexcept {
        const bool had_tun = state.tun != nullptr;
        // The caller holds mutex. Flush can reenter Encapsulate, so release receive_mutex first.
        {
            std::lock_guard lock(state.receive_mutex);
            state.tun = value;
        }
#if PP_WINRT_BATCH_SIZE > 1
        if (timer) {
            try {
                timer.Cancel();
            } catch (...) {
                Log::AppendError("Partout::Tun: timer cancellation failed: %s", WinRT::FromCurrentException().what());
            }
            timer = nullptr;
            if (pending_buffers) Flush(state.channel, stats.closing);
        }
#endif
#if PP_WINRT_BATCH_SIZE > 0
        pending_buffers = 0;
#endif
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
    VpnPacketBuffer packet{nullptr};
    try {
#if PP_WINRT_BATCH_SIZE > 1
        writer.Start(state_.writer, channel);
#endif
        packet = channel.GetVpnReceivePacketBuffer();
        const auto buffer = packet.Buffer();
        if (length > buffer.Capacity()) throw hresult_invalid_argument();
        memcpy(buffer.data(), bytes, length);
        buffer.Length(static_cast<uint32_t>(length));
        channel.AppendVpnReceivePacketBuffer(packet);
        packet = nullptr; // Ownership returned to the channel.
        ++writer.stats.packets;
#if PP_WINRT_BATCH_SIZE > 0
        if (++writer.pending_buffers >= PP_WINRT_BATCH_SIZE) writer.Flush(channel, writer.stats.threshold);
#endif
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
#if PP_WINRT_BATCH_SIZE > 0
                ++writer.pending_buffers;
                writer.Flush(channel, writer.stats.recovery);
#endif
            } catch (...) {}
        }
        SetLastError(static_cast<DWORD>(error));
        return -1;
    }
    return static_cast<int>(length);
}

} // namespace Partout
