// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include "../shared/Helpers.h"
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelStatus.h>
#include <partout/shared/TunnelCredentials.h>
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Partout::WinRT {
// Construct, use, and destroy each instance on the same thread.
// Native objects live only for the duration of a call in the caller's apartment.
class VpnProfiles final {
public:
    VpnProfiles(const std::wstring &package_family, std::chrono::steady_clock::time_point deadline);

    static void Validate(const std::string &id) {
        CheckId(id);
    }

    static void Validate(const Models::TaggedProfile &candidate,
                         const std::vector<Models::TaggedProfile> &profiles = {});

    std::vector<std::string> Ids() const;
    bool Contains(const std::string &id) const;
    winrt::hstring Name(const std::string &id) const;
    Models::TunnelStatus::eTunnelStatus ConnectionStatus(const std::string &id) const;

    void Save(const Models::TaggedProfile &profile, const std::string &uri, bool visible = false);
    void Connect(const Models::TaggedProfile &profile, const std::string &uri,
                 const std::optional<TunnelCredentials> &credentials);
    void Disconnect(const std::string &id);
    void Remove(const std::string &id);

private:
    using NativeProfile = winrt::Windows::Networking::Vpn::VpnPlugInProfile;

    static void CheckId(const std::string &id);
    static void CheckProfile(const Models::TaggedProfile &profile);
    static bool SameName(const winrt::hstring &lhs, const winrt::hstring &rhs);
    void Disconnect(const NativeProfile &profile);
    void Delete(const NativeProfile &profile);

    template <typename Start> auto Wait(Start start) const -> decltype(start().GetResults());
    template <typename Start> void WaitAndCheck(Start start) const;

    const std::chrono::steady_clock::time_point deadline_;
    Apartment apartment_;
    const winrt::hstring package_family_;
    winrt::Windows::Networking::Vpn::VpnManagementAgent agent_;
    std::vector<winrt::hstring> other_names_;
    std::map<std::string, NativeProfile> owned_;
};
} // namespace Partout::WinRT
