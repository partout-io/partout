// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "LoopbackSignal.h"
#include "TunnelController.h"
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
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Networking;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

bool TunnelController::IsMarker(VpnPacketBuffer const &packet) {
    const auto buffer = packet.Buffer();
    return buffer.Length() == 1 && static_cast<char>(buffer.data()[0]) == LoopbackMarker;
}

TunnelController::TunnelController(
    VpnChannel const &channel,
    PersistentStore store,
    Models::TunnelControllerOptions controller_options,
    std::function<bool(const char *)> on_cancel
)
    : controller_options_(std::move(controller_options)), store_(std::move(store)),
      state_(channel), on_cancel_(std::move(on_cancel)) {
    // Keep an implicit MTA available to the daemon actor and Go callbacks.
    // Activation factories can outlive an individual session.
    static const auto apartment = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        check_hresult(CoIncrementMTAUsage(&cookie));
        return cookie;
    }();
    (void)apartment;
}

TunnelController::~TunnelController() {
    monitor_.Stop();
    Close();
}

void TunnelController::AssociateTransport() {
    auto signal = std::make_shared<LoopbackSignal>(LoopbackMarker);
    const auto port = signal->Bind();
    Sockets::DatagramSocket transport;
    try {
        state_.channel.AssociateTransport(transport, nullptr);
        const auto connect = transport.ConnectAsync(HostName{L"127.0.0.1"}, to_hstring(port));
        if (connect.wait_for(TransportSetupTimeout) == AsyncStatus::Started) {
            connect.Cancel();
            throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        }
        connect.GetResults();
        const auto peer = std::stoul(transport.Information().LocalPort().c_str());
        if (!peer || peer > UINT16_MAX) throw hresult_invalid_argument();
        signal->Connect(static_cast<uint16_t>(peer));
    } catch (...) {
        transport.Close();
        throw;
    }
    signal_ = std::move(signal);
    signal_transport_ = transport;
    Log::AppendDebug("Partout::TunnelController: loopback transport ready");
}

std::unique_ptr<Tun> TunnelController::Open(const char *info_json) {
    auto tun = std::make_unique<Tun>(state_);
    if (!started_ || !started_->load()) {
        auto started = std::make_shared<std::atomic_bool>(true);
        const NetworkSettings settings{info_json, controller_options_};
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
            LoopbackSignal::Start(signal_, [channel = state_.channel](char marker) {
                SendMarker(channel, marker);
            }, LoopbackInterval);
        } catch (...) {
            Log::AppendError("Partout::TunnelController: loopback timer creation failed: HRESULT=0x%08x",
                static_cast<unsigned int>(to_hresult().value)
            );
        }
        Log::AppendInfo("Partout::TunnelController: channel opened: ipv4=%u, ipv6=%u, mtu=%u",
            settings.IPv4().Size(), settings.IPv6().Size(), settings.MTU()
        );
    }
    state_.SetTun(tun.get());
    return tun;
}

void TunnelController::LogSnapshot(const char *json) const noexcept {
    if (!controller_options_.logsSnapshots) return;
    try {
        Log::AppendDebug("Partout::TunnelController: snapshot: %s", Log::Sensitive(json));
    } catch (...) {}
}

void TunnelController::Cancel(const char *code) noexcept {
    if (on_cancel_(code)) return;
    if (signal_) signal_->Stop();
    state_.SetTun(nullptr);
    if (!started_ || !started_->load()) return;
    // Stop can reenter Disconnect, which joins the daemon actor running this
    // callback. Race Close for this channel generation without borrowing this.
    try {
        winrt::Windows::System::Threading::ThreadPool::RunAsync(
            [channel = state_.channel, started = started_](auto const &) noexcept {
                if (!started->exchange(false)) return;
                try {
                    channel.Stop();
                } catch (...) {
                    started->store(true);
                    Log::AppendError("Partout::TunnelController: cancellation failed");
                }
            }
        );
    } catch (...) {
        Log::AppendError("Partout::TunnelController: unable to schedule cancellation");
    }
}

void TunnelController::Close() noexcept {
    if (signal_) signal_->Stop();
    state_.SetTun(nullptr);
    if (started_ && started_->exchange(false)) {
        try {
            state_.channel.Stop();
        } catch (...) {
            Log::AppendError("Partout::TunnelController: close failed: HRESULT=0x%08x",
                static_cast<unsigned int>(to_hresult().value)
            );
        }
    }
    // Release setup resources even if channel startup failed.
    try {
        if (signal_transport_) signal_transport_.Close();
    } catch (...) {}
    signal_transport_ = nullptr;
    signal_.reset();
}

void TunnelController::Encapsulate(VpnPacketBufferList const &packets) {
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
