// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include "../shared/Helpers.h"
#include <partout/shared/TunnelCredentials.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Partout::WinRT {
// Construct, use, and destroy each instance on the same thread.
// Async operations may outlive the instance.
class VpnProfiles final {
public:
    using NativeProfile = winrt::Windows::Networking::Vpn::VpnPlugInProfile;
    using Operation = winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Networking::Vpn::VpnManagementErrorStatus>;

    struct Entry final {
        std::string id;
        std::string name;
        std::string uri;
    };

    VpnProfiles(const std::wstring &package_family, std::chrono::steady_clock::time_point deadline);

    static void Validate(const std::string &id) {
        CheckId(id);
    }

    static void Validate(const Entry &candidate, const std::vector<Entry> &entries = {});

    void Refresh();
    const std::map<std::string, NativeProfile> &Profiles() const { return owned_; }

    // A null operation means no change was necessary.
    void Wait(const Operation &operation) const;
    void Save(const Entry &entry, bool visible);
    void UpdateId(const std::string &current, const std::string &id, bool visible);
    Operation ConnectAsync(const Entry &entry, const std::optional<TunnelCredentials> &credentials, bool visible);
    Operation DisconnectAsync(const std::string &id);
    void Remove(const std::string &id);

private:
    static void CheckId(const std::string &id);
    static void CheckEntry(const Entry &entry);
    static bool SameName(const winrt::hstring &lhs, const winrt::hstring &rhs);
    void Delete(std::map<std::string, NativeProfile>::const_iterator it);
    void CheckDeadline() const;
    template <typename Async> auto WaitForResult(const Async &operation) const -> decltype(operation.GetResults());

    const std::chrono::steady_clock::time_point deadline_;
    Apartment apartment_;
    const winrt::hstring package_family_;
    winrt::Windows::Networking::Vpn::VpnManagementAgent agent_;
    std::vector<winrt::hstring> other_names_;
    std::map<std::string, NativeProfile> owned_;
};
} // namespace Partout::WinRT
