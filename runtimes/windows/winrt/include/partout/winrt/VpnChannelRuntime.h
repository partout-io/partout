// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <partout/Export.h>
#include <partout/Runtime.h>
#include <partout/models/PartoutErrorPair.h>
#include <partout/models/TunnelControllerOptions.h>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout {
// One runtime per channel. Callbacks must be serialized by the consumer.
// Profile and cache_dir are copied. Configure Partout::Log before connecting.
class VpnChannelRuntime final {
    using VpnChannel = winrt::Windows::Networking::Vpn::VpnChannel;
    using VpnPacketBuffer = winrt::Windows::Networking::Vpn::VpnPacketBuffer;
    using VpnPacketBufferList = winrt::Windows::Networking::Vpn::VpnPacketBufferList;

public:
    static constexpr auto StartupTimeout = std::chrono::seconds(30);
    static constexpr auto CredentialPromptTimeout = std::chrono::seconds(60);
    static constexpr auto AsyncPollInterval = std::chrono::milliseconds(20);

    // Called on the connecting thread or daemon actor. Return UTF-8 text or
    // an empty string to leave the message to Windows. Do not reenter the runtime.
    using ErrorLocalizer = std::function<std::string(const Models::PartoutErrorPair &)>;

    // Use the same nonempty environment prefix as WinRTTunnelStrategy.
    PARTOUT_RUNTIME_API VpnChannelRuntime(
        VpnChannel const &channel,
        const std::string &profile,
        const Runtime::DaemonOptions &daemon_options,
        std::string environment_prefix,
        Models::TunnelControllerOptions controller_options = {},
        ErrorLocalizer localize_error = {}
    );
    VpnChannelRuntime(const VpnChannelRuntime &) = delete;
    VpnChannelRuntime &operator=(const VpnChannelRuntime &) = delete;
    PARTOUT_RUNTIME_API ~VpnChannelRuntime();

    PARTOUT_RUNTIME_API void Connect(VpnChannel const &channel);
    PARTOUT_RUNTIME_API void Disconnect(VpnChannel const &channel);
    // Cancel can wake a concurrent Connect. Teardown stays serialized.
    PARTOUT_RUNTIME_API void Cancel() noexcept;

    PARTOUT_RUNTIME_API void Encapsulate(
        VpnChannel const &channel,
        VpnPacketBufferList const &packets,
        VpnPacketBufferList const &encapsulated_packets
    );
    PARTOUT_RUNTIME_API void Decapsulate(
        VpnChannel const &channel,
        VpnPacketBuffer const &packet,
        VpnPacketBufferList const &decapsulated_packets,
        VpnPacketBufferList const &control_packets
    );
    PARTOUT_RUNTIME_API void GetKeepAlivePayload(VpnChannel const &channel, VpnPacketBuffer &keep_alive_packet);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Partout
