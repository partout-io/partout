// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/tunnel/TunnelStrategy.h>
#include <functional>
#include <memory>
#include <winrt/base.h>

namespace Partout {
class WinRTTunnelStrategy final : public TunnelStrategy {
public:
    struct Coder final {
        // Store only the ID in XML. The plugin resolves it against the external profile store.
        static PARTOUT_RUNTIME_API Coder Default();

        std::function<winrt::hstring(const Models::TaggedProfile &)> encode;
        // Return nullopt for unknown configurations. Only the profile ID is required.
        std::function<std::optional<Models::TaggedProfile>(const winrt::hstring &)> decode;
    };

    PARTOUT_RUNTIME_API WinRTTunnelStrategy(
        std::string server_uri, std::string environment_prefix, Coder coder
    );
    PARTOUT_RUNTIME_API ~WinRTTunnelStrategy() override;

    // Validate against the committed snapshot before writing to the external store.
    PARTOUT_RUNTIME_API void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const override;

    PARTOUT_RUNTIME_API void Prepare(const std::vector<Models::TaggedProfile> &profiles) override;
    PARTOUT_RUNTIME_API void Save(const Models::TaggedProfile &profile) override;
    PARTOUT_RUNTIME_API void Remove(const std::string &id) override;
    PARTOUT_RUNTIME_API void Connect(const std::string &id) override;
    PARTOUT_RUNTIME_API void ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) override;
    PARTOUT_RUNTIME_API void Disconnect(const std::string &id) override;
    PARTOUT_RUNTIME_API void Cancel() noexcept override;

    PARTOUT_RUNTIME_API std::vector<Models::TunnelSnapshot> Fetch() override;
    PARTOUT_RUNTIME_API std::map<std::string, PartoutError> ObservationErrors() const override;
    PARTOUT_RUNTIME_API std::optional<TunnelEnvironment> Environment(const std::string &id) const override;

private:
    void WillRemove(const std::string &id) override;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
