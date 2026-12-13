// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "TunnelController.h"
#include "TunSettings.h"
#include <windows.h>
#include <partout/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Storage.Streams.h>
#include <chrono>
#include <mutex>
#include <utility>

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Networking;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

TunnelController::TunnelController(
    VpnChannel const &channel, Models::TunnelControllerOptions controller_options
)
    : controller_options_(std::move(controller_options)), state_(channel) {
    // Keep an implicit MTA available to the daemon actor and passive callers.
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
    // The channel requires an associated transport. All LINK traffic stays
    // on independent sockets, including the initial handshake and rebinds.
    Sockets::DatagramSocket idle;
    try {
        state_.channel.AssociateTransport(idle, nullptr);
        // TEST-NET-1 avoids DNS and any dependency on a real server.
        const auto connect = idle.ConnectAsync(HostName{L"192.0.2.1"}, L"9");
        if (connect.wait_for(TunnelController::TransportSetupTimeout) == AsyncStatus::Started) {
            connect.Cancel();
            throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        }
        connect.GetResults();
    } catch (...) {
        idle.Close();
        throw;
    }
    idle_transport_ = idle;
    Log::AppendDebug("Partout::TunnelController: idle UDP transport ready");
}

std::unique_ptr<Tun> TunnelController::Open(const char *info_json) {
    auto tun = std::make_unique<Tun>(state_);
    if (!started_) {
        const TunSettings settings{info_json, controller_options_};
        if (!idle_transport_) AssociateTransport();
        // Windows requires null for an absent address family, not an empty view.
        state_.channel.StartWithMainTransport(
            settings.IPv4().Size() ? settings.IPv4().GetView() : nullptr,
            settings.IPv6().Size() ? settings.IPv6().GetView() : nullptr, VpnInterfaceId{nullptr},
            settings.Routes(), settings.Domains(), settings.MTU(), settings.MaxFrame(), false,
            idle_transport_
        );
        started_ = true;
        Log::AppendInfo("Partout::TunnelController: channel opened: ipv4=%u, ipv6=%u, mtu=%u",
            settings.IPv4().Size(), settings.IPv6().Size(), settings.MTU()
        );
    }
    std::lock_guard lock(state_.receive_mutex);
    state_.tun = tun.get();
    return tun;
}

void TunnelController::Close() noexcept {
    {
        std::lock_guard lock(state_.receive_mutex);
        if (auto tun = std::exchange(state_.tun, nullptr)) {
            tun->stopped_ = true;
        }
    }
    std::lock_guard lock(state_.write_mutex);
    if (std::exchange(started_, false)) {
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
        if (idle_transport_) idle_transport_.Close();
    } catch (...) {}
    idle_transport_ = nullptr;
}

void TunnelController::Encapsulate(VpnPacketBufferList const &packets) {
    const auto count = packets.Size();
    std::lock_guard lock(state_.receive_mutex);
    const auto tun = state_.tun;
    if (!tun) return;
    // VpnPacketBufferList's iterable view may be empty despite a nonzero Size.
    // Rotate through the native list, restoring ownership before invoking user code.
    // Windows reclaims these input buffers when the plugin callback returns.
    for (uint32_t i = 0; i < count; ++i) {
        const auto packet = packets.RemoveAtBegin();
        packets.Append(packet);
        const auto buffer = packet.Buffer();
        tun->queue_.Push(buffer.data(), buffer.Length());
    }
}
} // namespace Partout
