// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "Channel.h"
#include "LoopbackSignal.h"
#include "NetworkSettings.h"
#include <windows.h>
#include <partout/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.Threading.h>
#include <chrono>
#include <mutex>
#include <utility>

namespace {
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

bool Channel::IsMarker(VpnPacketBuffer const &packet) {
    const auto buffer = packet.Buffer();
    return buffer.Length() == 1 && static_cast<char>(buffer.data()[0]) == LoopbackMarker;
}

Channel::Channel(VpnChannel const &channel) : state_(channel) {}

Channel::~Channel() {
    if (signal_) signal_->Stop();
    state_.SetTun(nullptr);
    if (started_ && started_->exchange(false)) {
        try {
            state_.channel.Stop();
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
        state_.channel.AssociateTransport(transport, nullptr);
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
    auto tun = std::make_unique<Tun>(state_);
    if (!started_ || !started_->load()) {
        auto started = std::make_shared<std::atomic_bool>(true);
        const NetworkSettings settings{info_json, options};
        if (!signal_transport_) AssociateTransport();
        // Windows requires null for an absent address family, not an empty view.
        state_.channel.StartWithMainTransport(
            settings.IPv4().Size() ? settings.IPv4().GetView() : nullptr,
            settings.IPv6().Size() ? settings.IPv6().GetView() : nullptr, VpnInterfaceId{nullptr},
            settings.Routes(), settings.Domains(), settings.MTU(), settings.MaxFrame(), false,
            signal_transport_
        );
        started_ = std::move(started);
        try {
            LoopbackSignal::Start(
                signal_,
                [channel = state_.channel](char marker) {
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
    state_.SetTun(tun.get());
    return tun;
}

void Channel::StopAsync() noexcept {
    if (signal_) signal_->Stop();
    state_.SetTun(nullptr);
    if (!started_ || !started_->load()) return;
    // Stop can reenter Disconnect, which joins the daemon actor running this
    // callback. Share the stop flag with the destructor without capturing this.
    try {
        winrt::Windows::System::Threading::ThreadPool::RunAsync(
            [channel = state_.channel, started = started_](auto const &) noexcept {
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

void Channel::Encapsulate(VpnPacketBufferList const &packets) {
    std::lock_guard lock(state_.receive_mutex);
    const auto tun = state_.tun;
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
} // namespace Partout
