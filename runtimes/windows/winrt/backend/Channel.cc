// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "Channel.h"
#include "Errors.h"
#include "LoopbackSignal.h"
#include "NetworkSettings.h"
#include <windows.h>
#include <partout/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.Threading.h>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>

namespace {
constexpr int BatchSize = 16;
constexpr std::chrono::milliseconds AutoFlushInterval{5};
constexpr auto TransportSetupTimeout = std::chrono::seconds(5);
constexpr char LoopbackMarker = 'P';
// Keep this low, 5 seconds already triggers Windows suspension.
constexpr auto LoopbackInterval = std::chrono::seconds(2);

void SendMarker(winrt::Windows::Networking::Vpn::VpnChannel const &channel, char marker) {
    const auto packet = channel.GetVpnSendPacketBuffer();
    try {
        const auto buffer = packet.Buffer();
        buffer.Length(1);
        buffer.data()[0] = marker;
        channel.AppendVpnSendPacketBuffer(packet);
    } catch (...) {
        // Best effort to return the unused buffer before ownership transfers.
        try {
            packet.Buffer().Length(0);
            channel.AppendVpnSendPacketBuffer(packet);
            channel.FlushVpnSendPacketBuffers();
        } catch (...) {}
        throw;
    }
    channel.FlushVpnSendPacketBuffers();
}

} // namespace

using namespace winrt;
using namespace winrt::Windows::Networking;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {
struct Channel::Writer final {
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

    void Reset(VpnChannel const &channel, bool had_tun) noexcept {
        if (pending_buffers) Flush(channel, stats.closing);
        pending_buffers = 0;
        flush_error = ERROR_SUCCESS;
        retry_after = {};
        if (had_tun) stats.Report();
        stats = {};
    }
};

bool Channel::IsMarker(VpnPacketBuffer const &packet) {
    const auto buffer = packet.Buffer();
    return buffer.Length() == 1 && static_cast<char>(buffer.data()[0]) == LoopbackMarker;
}

Channel::Channel(VpnChannel const &channel)
    : vpn_channel_(channel), writer_(std::make_shared<Writer>()) {}

Channel::~Channel() {
    if (signal_) signal_->Stop();
    Detach();
    if (started_ && started_->exchange(false)) {
        try {
            vpn_channel_.Stop();
        } catch (...) {
            Log::AppendError("Partout::Channel: stop failed: HRESULT=0x%08x",
                static_cast<unsigned int>(to_hresult().value)
            );
        }
    }
    // Release setup resources even if channel startup failed.
    try {
        if (signal_transport_) signal_transport_.Close();
    } catch (...) {}
}

void Channel::AssociateTransport() {
    auto signal = std::make_shared<LoopbackSignal>(LoopbackMarker);
    Sockets::DatagramSocket transport;
    try {
        vpn_channel_.AssociateTransport(transport, nullptr);
        LoopbackSignal::Connect(signal, transport, TransportSetupTimeout);
    } catch (...) {
        transport.Close();
        throw;
    }
    signal_ = std::move(signal);
    signal_transport_ = transport;
    Log::AppendDebug("Partout::Channel: loopback transport ready");
}

std::unique_ptr<Tun> Channel::Start(const char *info_json, const Models::TunnelControllerOptions &options) {
    auto tun = std::make_unique<Tun>(*this);
    if (!started_ || !started_->load()) {
        auto started = std::make_shared<std::atomic_bool>(true);
        const NetworkSettings settings{info_json, options};
        if (!signal_transport_) AssociateTransport();
        // Windows requires null for an absent address family, not an empty view.
        vpn_channel_.StartWithMainTransport(
            settings.IPv4().Size() ? settings.IPv4().GetView() : nullptr,
            settings.IPv6().Size() ? settings.IPv6().GetView() : nullptr, VpnInterfaceId{nullptr},
            settings.Routes(), settings.Domains(), settings.MTU(), settings.MaxFrame(), false,
            signal_transport_
        );
        started_ = std::move(started);
        try {
            LoopbackSignal::Start(
                signal_,
                [channel = vpn_channel_](char marker) {
                    SendMarker(channel, marker);
                },
                LoopbackInterval
            );
        } catch (...) {
            Log::AppendError("Partout::Channel: loopback timer creation failed: HRESULT=0x%08x",
                static_cast<unsigned int>(to_hresult().value)
            );
        }
        Log::AppendInfo("Partout::Channel: channel started: ipv4=%u, ipv6=%u, mtu=%u",
            settings.IPv4().Size(), settings.IPv6().Size(), settings.MTU()
        );
    }
    Attach(*tun);
    return tun;
}

void Channel::StopAsync() noexcept {
    if (signal_) signal_->Stop();
    Detach();
    if (!started_ || !started_->load()) return;
    // Stop can reenter Disconnect, which joins the daemon actor running this
    // callback. Share the stop flag with the destructor without capturing this.
    try {
        winrt::Windows::System::Threading::ThreadPool::RunAsync(
            [channel = vpn_channel_, started = started_](auto const &) noexcept {
                if (!started->exchange(false)) return;
                try {
                    channel.Stop();
                } catch (...) {
                    started->store(true);
                    Log::AppendError("Partout::Channel: cancellation failed");
                }
            }
        );
    } catch (...) {
        Log::AppendError("Partout::Channel: unable to schedule cancellation");
    }
}

void Channel::Attach(Tun &tun) noexcept {
    std::lock_guard lock(writer_->mutex);
    ReplaceTunLocked(&tun);
}

void Channel::Detach(const Tun *expected) noexcept {
    std::lock_guard lock(writer_->mutex);
    // An older TUN can outlive its replacement.
    if (expected && tun_ != expected) return;
    ReplaceTunLocked(nullptr);
}

void Channel::ReplaceTunLocked(Tun *tun) noexcept {
    const bool had_tun = tun_ != nullptr;
    {
        std::lock_guard lock(receive_mutex_);
        tun_ = tun;
    }
    // Flushing can reenter Encapsulate, so release the receive lock first.
    writer_->Reset(vpn_channel_, had_tun);
}

void Channel::Encapsulate(VpnPacketBufferList const &packets) {
    std::lock_guard lock(receive_mutex_);
    const auto tun = tun_;
    if (!tun) return;
    const auto count = packets.Size();
    // VpnPacketBufferList's iterable view may be empty despite a nonzero Size.
    // Rotate through the native list, restoring ownership before invoking user code.
    // Windows reclaims these input buffers when the plugin callback returns.
    for (uint32_t i = 0; i < count; ++i) {
        const auto packet = packets.RemoveAtBegin();
        packets.Append(packet);
        const auto buffer = packet.Buffer();
        tun->Push(buffer.data(), buffer.Length());
    }
}

int Channel::Write(const Tun &source, const uint8_t *bytes, size_t length) noexcept {
    if (!bytes || !length || length > INT_MAX) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    auto &writer = *writer_;
    std::lock_guard lock(writer.mutex);
    if (tun_ != &source) {
        SetLastError(ERROR_OPERATION_ABORTED);
        return -1;
    }
    // A failed flush leaves the batch pending without a timer. Retry only on demand.
    if (writer.flush_error != ERROR_SUCCESS) {
        const auto error = std::chrono::steady_clock::now() < writer.retry_after
            ? writer.flush_error
            : writer.Flush(vpn_channel_, writer.stats.recovery);
        if (error != ERROR_SUCCESS) {
            SetLastError(error);
            return -1;
        }
    }
    VpnPacketBuffer packet{nullptr};
    try {
        packet = vpn_channel_.GetVpnReceivePacketBuffer();
        const auto buffer = packet.Buffer();
        if (length > buffer.Capacity()) throw hresult_invalid_argument();
        memcpy(buffer.data(), bytes, length);
        buffer.Length(static_cast<uint32_t>(length));
        vpn_channel_.AppendVpnReceivePacketBuffer(packet);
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
                vpn_channel_.AppendVpnReceivePacketBuffer(packet);
                ++writer.pending_buffers;
                writer.Flush(vpn_channel_, writer.stats.recovery);
            } catch (...) {}
        }
        SetLastError(static_cast<DWORD>(error));
        return -1;
    }
    const auto error = writer.Append(writer_, vpn_channel_);
    if (error != ERROR_SUCCESS) {
        SetLastError(error);
        return -1;
    }
    return static_cast<int>(length);
}

} // namespace Partout
