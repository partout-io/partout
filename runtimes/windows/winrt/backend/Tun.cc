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
#include <cstring>
#include <mutex>

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

struct Tun::State::Writer final {
    std::mutex mutex;
#if PP_WINRT_BATCH_SIZE > 1
    Windows::System::Threading::ThreadPoolTimer timer{nullptr};
    uint32_t pending = 0;

    void Flush(VpnChannel const &channel) noexcept {
        if (!pending) return;
        try {
            channel.FlushVpnReceivePacketBuffers();
            pending = 0;
        } catch (...) {
            Log::AppendError("Partout::Tun: flush failed: %s", WinRT::FromCurrentException().what());
        }
    }

    void Start(const std::shared_ptr<Writer> &self, VpnChannel const &channel) {
        if (timer) return;
        timer = Windows::System::Threading::ThreadPoolTimer::CreatePeriodicTimer(
            [weak = std::weak_ptr<Writer>{self}, channel](auto const &source) {
                if (auto writer = weak.lock()) {
                    std::lock_guard lock(writer->mutex);
                    if (writer->timer == source) writer->Flush(channel);
                }
            },
            std::chrono::milliseconds{5}
        );
    }
#endif

    void Replace(State &state, Tun *value) noexcept {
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
            Flush(state.channel);
            pending = 0;
        }
#endif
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
#if PP_WINRT_BATCH_SIZE > 1
        if (++writer.pending >= PP_WINRT_BATCH_SIZE) writer.Flush(channel);
#elif PP_WINRT_BATCH_SIZE == 1
        channel.FlushVpnReceivePacketBuffers();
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
#if PP_WINRT_BATCH_SIZE > 1
                ++writer.pending;
                writer.Flush(channel);
#elif PP_WINRT_BATCH_SIZE == 1
                channel.FlushVpnReceivePacketBuffers();
#endif
            } catch (...) {}
        }
        SetLastError(static_cast<DWORD>(error));
        return -1;
    }
    return static_cast<int>(length);
}

} // namespace Partout
