// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/tunnel/Tunnel.h>
#include <partout/Runtime.h>
#include <partout/winrt/WinRTTunnelStrategy.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <memory>

int main() {
    if (Partout::Runtime::Version().empty()) return 1;
    constexpr char EnvironmentPrefix[] = "RuntimeLinkTests";
    // Construction and cancellation do not alter VPN registrations.
    Partout::Tunnel tunnel(std::make_unique<Partout::WinRTTunnelStrategy>(
        "https://localhost", EnvironmentPrefix, Partout::WinRTTunnelStrategy::Coder::Default()
    ));
    tunnel.Cancel();
    try {
        // Resolves runtime methods against the combined shared library.
        // Rejects an absent channel before touching OS VPN configuration.
        Partout::Runtime::DaemonOptions options{};
        options.cache_dir = std::string("temporary-cache");
        options.starts_immediately = true;
        options.crypto = Partout::Runtime::CryptoBackend::MbedTLS;
        Partout::VpnChannelRuntime runtime(nullptr, std::string("{}"), options, EnvironmentPrefix);
        return 2;
    } catch (const Partout::PartoutError &error) {
        if (error.Code().value != Partout::Models::PartoutErrorCode::invalidValue || !error.reason) return 3;
        try {
            std::rethrow_exception(error.reason);
        } catch (const winrt::hresult_invalid_argument &) {
            return 0;
        }
        return 4;
    }
}
