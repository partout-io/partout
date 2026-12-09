// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#ifdef PARTOUT_SDK_CPP_RUNTIME
#include <partout/Runtime.h>
#ifdef _WIN32
#include <partout/PartoutError.h>
#include <partout/winrt/VpnChannelRuntime.h>
#endif
#else
#include <partout.h>
#endif

int main() {
#ifdef PARTOUT_SDK_CPP_RUNTIME
    const auto version = Partout::Runtime::Version();
    if (version.empty()) return 1;
    Partout::Runtime::InitializeLog({});
#ifdef _WIN32
    try {
        // Validate runtime linkage without creating an OS VPN connection.
        Partout::VpnChannelRuntime runtime(nullptr, "{}", {}, {});
        return 2;
    } catch (const Partout::PartoutError &error) {
        return error.Code().value == Partout::Models::PartoutErrorCode::invalidValue ? 0 : 3;
    }
#endif
    return 0;
#else
    const char *version = partout_version();
    if (!version || !version[0]) return 1;
    partout_daemon_bindings bindings = {};
    if (!partout_daemon_bindings_set_platform(&bindings)) return 2;
    const bool has_tunnel = bindings.controller_functions.set_tunnel != nullptr;
    if (bindings.release) bindings.release(&bindings);
    return has_tunnel ? 0 : 2;
#endif
}
