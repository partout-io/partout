// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <windows.h>
#include "Tun.h"
#include <partout/Log.h>
#include <winrt/Windows.Storage.Streams.h>
#include <climits>
#include <cstring>
#include <mutex>

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

int Tun::Write(const uint8_t *bytes, size_t length) noexcept {
    if (!bytes || !length || length > INT_MAX) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    std::lock_guard lock(state_.write_mutex);
    if (stopped_) {
        SetLastError(ERROR_OPERATION_ABORTED);
        return -1;
    }
    const auto &channel = state_.channel;
    VpnPacketBuffer packet{nullptr};
    try {
        packet = channel.GetVpnReceivePacketBuffer();
        const auto buffer = packet.Buffer();
        if (length > buffer.Capacity()) throw hresult_invalid_argument();
        memcpy(buffer.data(), bytes, length);
        buffer.Length(static_cast<uint32_t>(length));
        channel.AppendVpnReceivePacketBuffer(packet);
        packet = nullptr; // Ownership returned to the channel.
        channel.FlushVpnReceivePacketBuffers();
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
                channel.FlushVpnReceivePacketBuffers();
            } catch (...) {}
        }
        SetLastError(static_cast<DWORD>(error));
        return -1;
    }
    return static_cast<int>(length);
}

Tun::Tun(State &state) : state_(state) {}

Tun::~Tun() noexcept {
    std::lock_guard lock(state_.receive_mutex);
    // An older handle may be freed after Open publishes its replacement.
    if (state_.tun == this) state_.tun = nullptr;
}

} // namespace Partout
