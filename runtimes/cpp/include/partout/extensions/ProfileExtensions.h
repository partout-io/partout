// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/extensions/ModuleExtensions.h>
#include <partout/models/TunnelRemoteInfoWrapper.h>

namespace Partout::Profile {
// Visit active profile modules in order, inserting negotiated settings after their source.
PARTOUT_RUNTIME_API void ForEachTunnelModule(
    const Models::TunnelRemoteInfoWrapper &info,
    const std::function<void(const Models::TaggedModule &)> &apply
);

// Prepare every active module. The connection-local result must never be saved.
PARTOUT_RUNTIME_API Models::TaggedProfile PrepareInteractive(
    const Models::TaggedProfile &profile, const CredentialPrompt &prompt
);
}
