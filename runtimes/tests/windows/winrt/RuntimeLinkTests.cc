// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/frontend/BaseTunnel.h>
#include <partout/shared/Runtime.h>
#include <partout/winrt/Tunnel.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <memory>

int main() {
    if (Partout::Runtime::Version().empty()) return 1;
    constexpr char EnvironmentPrefix[] = "RuntimeLinkTests";
    // Construction and cancellation do not alter VPN registrations.
    std::unique_ptr<Partout::BaseTunnel> tunnel = std::make_unique<Partout::WinRT::Tunnel>(
        "https://localhost", EnvironmentPrefix
    );
    tunnel->Cancel();
    const auto load_profile = [](const std::string &) {
        return Partout::Models::TaggedProfile{};
    };
    try {
        Partout::WinRT::VpnChannelRuntime missing_loader({}, EnvironmentPrefix, {}, {});
        return 5;
    } catch (const Partout::PartoutError &error) {
        if (error.Code().value != Partout::Models::PartoutErrorCode::invalidValue) return 6;
    }
    try {
        // Resolves runtime methods against the combined shared library.
        // Rejects an absent channel before touching OS VPN configuration.
        Partout::WinRT::VpnChannelRuntime runtime({}, EnvironmentPrefix, {}, load_profile);
        runtime.Connect(nullptr);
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
