// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <chrono>
#include <functional>
#include <partout/models/PartoutErrorPair.h>
#include <partout/Export.h>
#include <partout/Runtime.h>
#include <partout/models/TunnelControllerOptions.h>
#include <memory>
#include <winrt/Windows.ApplicationModel.Background.h>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout {
// One runtime per channel. Callbacks must be serialized by the consumer.
// Profile and cache_dir are copied. Configure Partout::Log before connecting.
class VpnChannelRuntime final {
public:
    // Maximum wait for the started tunnel engine to report a connected state.
    static constexpr auto StartupTimeout = std::chrono::seconds(30);
    // Maximum time allowed for the user to complete an interactive credential prompt.
    static constexpr auto CredentialPromptTimeout = std::chrono::seconds(60);
    // Delay between checks for credential completion, cancellation, or timeout.
    static constexpr auto AsyncPollInterval = std::chrono::milliseconds(20);

    // Called on the connecting thread or daemon actor. Return UTF-8 text or
    // an empty string to leave the message to Windows. Do not reenter the runtime.
    using ErrorLocalizer = std::function<std::string(const Models::PartoutErrorPair &)>;

    // Use the same nonempty environment prefix as WinRTTunnelStrategy.
    PARTOUT_RUNTIME_API VpnChannelRuntime(
        winrt::Windows::Networking::Vpn::VpnChannel const &channel,
        const std::string &profile,
        const Runtime::DaemonOptions &daemon_options,
        std::string environment_prefix,
        Models::TunnelControllerOptions controller_options = {},
        ErrorLocalizer localize_error = {}
    );
    VpnChannelRuntime(const VpnChannelRuntime &) = delete;
    VpnChannelRuntime &operator=(const VpnChannelRuntime &) = delete;
    PARTOUT_RUNTIME_API ~VpnChannelRuntime();

    // Call before returning from Run after dispatching a VPN event to a connected session.
    PARTOUT_RUNTIME_API void RetainBackgroundTask(
        winrt::Windows::ApplicationModel::Background::IBackgroundTaskInstance const &task
    ) noexcept;
    PARTOUT_RUNTIME_API void Connect(winrt::Windows::Networking::Vpn::VpnChannel const &channel);
    PARTOUT_RUNTIME_API void Disconnect(winrt::Windows::Networking::Vpn::VpnChannel const &channel);
    PARTOUT_RUNTIME_API void Encapsulate(
        winrt::Windows::Networking::Vpn::VpnChannel const &channel,
        winrt::Windows::Networking::Vpn::VpnPacketBufferList const &packets,
        winrt::Windows::Networking::Vpn::VpnPacketBufferList const &encapsulated_packets
    );
    PARTOUT_RUNTIME_API void Decapsulate(
        winrt::Windows::Networking::Vpn::VpnChannel const &channel,
        winrt::Windows::Networking::Vpn::VpnPacketBuffer const &packet,
        winrt::Windows::Networking::Vpn::VpnPacketBufferList const &decapsulated_packets,
        winrt::Windows::Networking::Vpn::VpnPacketBufferList const &control_packets
    );
    PARTOUT_RUNTIME_API void GetKeepAlivePayload(
        winrt::Windows::Networking::Vpn::VpnChannel const &channel,
        winrt::Windows::Networking::Vpn::VpnPacketBuffer &keep_alive_packet
    );
    // Wakes startup; may run concurrently with Connect. Teardown stays serialized.
    PARTOUT_RUNTIME_API void Cancel() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Partout
