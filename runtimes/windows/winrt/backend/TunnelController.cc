// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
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

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Networking;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {

TunnelController::TunnelController(
    VpnChannel const &channel,
    const std::string &profile_id,
    Models::TunnelControllerOptions controller_options,
    std::function<bool(const char *)> on_cancel
)
    : controller_options_(std::move(controller_options)), store_(profile_id),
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
    if (!started_ || !started_->load()) {
        auto started = std::make_shared<std::atomic_bool>(true);
        const NetworkSettings settings{info_json, controller_options_};
        if (!idle_transport_) AssociateTransport();
        // Windows requires null for an absent address family, not an empty view.
        state_.channel.StartWithMainTransport(
            settings.IPv4().Size() ? settings.IPv4().GetView() : nullptr,
            settings.IPv6().Size() ? settings.IPv6().GetView() : nullptr, VpnInterfaceId{nullptr},
            settings.Routes(), settings.Domains(), settings.MTU(), settings.MaxFrame(), false,
            idle_transport_
        );
        started_ = std::move(started);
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
        if (idle_transport_) idle_transport_.Close();
    } catch (...) {}
    idle_transport_ = nullptr;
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
