// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <functional>
#include <partout/shared/Export.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/TunnelEnvironment.h>
#include <partout/models/OpenVpnConfiguration.h>
#include <partout/models/TaggedModule.h>

namespace Partout {
// Returns a username and either a password or, when requested, an OTP in password.
using CredentialPrompt = std::function<TunnelCredentials(bool needs_otp)>;
}

namespace Partout::Module {
PARTOUT_RUNTIME_API bool IsInteractive(const Models::TaggedModule &module);

// Prepare connection-local credentials when required; preserve other modules.
// The returned module must never be saved.
PARTOUT_RUNTIME_API Models::TaggedModule PrepareInteractive(
    const Models::TaggedModule &module, const CredentialPrompt &prompt
);
}

namespace Partout::TunnelEnvironmentKeys::OpenVPN {
inline constexpr TunnelEnvironmentKey<Models::OpenVpnConfiguration> ServerConfiguration{
    "OpenVPN.serverConfiguration"
};
}
