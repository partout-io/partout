// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <partout/shared/Export.h>
#include <partout/shared/Runtime.h>
#include <partout/models/PartoutErrorPair.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelControllerOptions.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace Partout::WinRT {
// Share one runtime across the host's VPN activations. Sessions are keyed by
// VpnChannel.Id. Loaders and localizers can be called concurrently.
// Keep the runtime alive until all callbacks return.
class VpnChannelRuntime final {
    using VpnChannel = winrt::Windows::Networking::Vpn::VpnChannel;
    using VpnPacketBuffer = winrt::Windows::Networking::Vpn::VpnPacketBuffer;
    using VpnPacketBufferList = winrt::Windows::Networking::Vpn::VpnPacketBufferList;

public:
    static constexpr auto StartupTimeout = std::chrono::seconds(30);
    static constexpr auto CredentialPromptTimeout = std::chrono::seconds(60);
    static constexpr auto AsyncPollInterval = std::chrono::milliseconds(20);

    // May run on the daemon actor. Return empty text to use the Windows message.
    using ErrorLocalizer = std::function<std::string(const Models::PartoutErrorPair &)>;

    // Load the profile identified by the channel configuration.
    using ProfileLoader = std::function<Models::TaggedProfile(const std::string &id)>;
    // Snapshot mutable preferences separately for each connection.
    using ControllerOptionsLoader = std::function<Models::TunnelControllerOptions()>;

    PARTOUT_RUNTIME_API VpnChannelRuntime(
        Runtime::DaemonOptions daemon_options,
        std::string environment_prefix,
        ControllerOptionsLoader load_controller_options,
        ProfileLoader load_profile,
        ErrorLocalizer localize_error = {}
    );
    PARTOUT_RUNTIME_API ~VpnChannelRuntime();
    VpnChannelRuntime(const VpnChannelRuntime &) = delete;
    VpnChannelRuntime &operator=(const VpnChannelRuntime &) = delete;

    PARTOUT_RUNTIME_API void Connect(VpnChannel const &channel);
    // During startup, requests cancellation and lets Connect finish teardown.
    PARTOUT_RUNTIME_API void Disconnect(VpnChannel const &channel) noexcept;
    PARTOUT_RUNTIME_API void Encapsulate(VpnChannel const &channel, VpnPacketBufferList const &packets);
    PARTOUT_RUNTIME_API void Decapsulate(VpnChannel const &channel, VpnPacketBuffer const &packet);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace Partout::WinRT
