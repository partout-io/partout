// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "VpnProfiles.h"
#include "../shared/Errors.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Security.Credentials.h>

namespace Partout::WinRT {
using Status = winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus;
using Code = Models::PartoutErrorCode;

VpnProfiles::VpnProfiles(const std::wstring &package_family,
                         std::chrono::steady_clock::time_point deadline)
    : deadline_(deadline), package_family_(package_family) {
    if (package_family_.empty()) throw PartoutError({Code::invalidValue});
    const auto entries = Wait([this] {
        return agent_.GetProfilesAsync();
    });
    for (const auto &entry : entries) {
        const auto plugin = entry.try_as<NativeProfile>();
        if (plugin && plugin.VpnPluginPackageFamilyName() == package_family_) {
            if (auto id = Coder::DecodeId(plugin.CustomConfiguration())) {
                if (!owned_.emplace(*id, plugin).second) throw PartoutError({Code::conflict});
                continue;
            }
        }
        other_names_.push_back(entry.ProfileName());
    }
}

void VpnProfiles::CheckId(const std::string &id) {
    if (id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
}

void VpnProfiles::CheckProfile(const Models::TaggedProfile &profile) {
    CheckId(profile.id);
    if (profile.name.empty() || profile.name.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
}

void VpnProfiles::Validate(const Models::TaggedProfile &candidate,
                           const std::vector<Models::TaggedProfile> &profiles) {
    CheckProfile(candidate);
    if (profiles.empty()) return;
    const auto name = winrt::to_hstring(candidate.name);
    for (const auto &profile : profiles) {
        if (profile.id != candidate.id && SameName(name, winrt::to_hstring(profile.name)))
            throw PartoutError({Code::conflict});
    }
}

std::vector<std::string> VpnProfiles::Ids() const {
    std::vector<std::string> ids;
    ids.reserve(owned_.size());
    for (const auto &[id, profile] : owned_)
        ids.push_back(id);
    return ids;
}

bool VpnProfiles::Contains(const std::string &id) const {
    return owned_.count(id) != 0;
}

winrt::hstring VpnProfiles::Name(const std::string &id) const {
    return owned_.at(id).ProfileName();
}

Models::TunnelStatus::eTunnelStatus VpnProfiles::ConnectionStatus(const std::string &id) const {
    return DecodeVpnStatus(owned_.at(id).ConnectionStatus());
}

void VpnProfiles::Save(const Models::TaggedProfile &profile, const std::string &uri, bool visible) {
    const auto name = winrt::to_hstring(profile.name);
    for (const auto &other : other_names_) {
        if (SameName(name, other)) throw PartoutError({Code::conflict});
    }
    for (const auto &[id, other] : owned_) {
        if (id != profile.id && SameName(name, other.ProfileName()))
            throw PartoutError({Code::conflict});
    }
    const auto old = owned_.find(profile.id);
    const bool update = old != owned_.end() && SameName(name, old->second.ProfileName());
    if (!update && old != owned_.end() && old->second.ConnectionStatus() != Status::Disconnected)
        throw PartoutError({Code::invalidValue});
    const auto target = update ? old->second : NativeProfile{};
    target.ProfileName(name);
    target.VpnPluginPackageFamilyName(package_family_);
    target.CustomConfiguration(Coder::EncodeId(profile.id));
    target.RememberCredentials(false);
    target.RequireVpnClientAppUI(visible);
    target.ServerUris().Clear();
    target.ServerUris().Append(winrt::Windows::Foundation::Uri(winrt::to_hstring(uri)));
    WaitAndCheck([&] {
        return update ? agent_.UpdateProfileFromObjectAsync(target)
                      : agent_.AddProfileFromObjectAsync(target);
    });
    // Windows keys profiles by name. Retire the old name after adding the new one.
    if (!update && old != owned_.end()) Delete(old->second);
    owned_.insert_or_assign(profile.id, target);
}

void VpnProfiles::Connect(const Models::TaggedProfile &profile, const std::string &uri,
                          const std::optional<TunnelCredentials> &credentials) {
    const auto it = owned_.find(profile.id);
    if (it == owned_.end()) {
        Save(profile, uri);
    } else if (it->second.ConnectionStatus() == Status::Connected) {
        return;
    }
    const auto &target = owned_.at(profile.id);
    if (credentials) {
        const winrt::Windows::Security::Credentials::PasswordCredential cred(
            target.ProfileName(), winrt::to_hstring(credentials->username),
            winrt::to_hstring(credentials->password));
        WaitAndCheck([&] {
            return agent_.ConnectProfileWithPasswordCredentialAsync(target, cred);
        });
        return;
    }
    WaitAndCheck([&] {
        return agent_.ConnectProfileAsync(target);
    });
}

void VpnProfiles::Disconnect(const std::string &id) {
    const auto it = owned_.find(id);
    if (it != owned_.end()) Disconnect(it->second);
}

void VpnProfiles::Remove(const std::string &id) {
    const auto it = owned_.find(id);
    if (it == owned_.end()) return;
    Disconnect(it->second);
    Delete(it->second);
    owned_.erase(it);
}

bool VpnProfiles::SameName(const winrt::hstring &lhs, const winrt::hstring &rhs) {
    return CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void VpnProfiles::Disconnect(const NativeProfile &profile) {
    if (profile.ConnectionStatus() != Status::Disconnected)
        WaitAndCheck([&] {
            return agent_.DisconnectProfileAsync(profile);
        });
}

void VpnProfiles::Delete(const NativeProfile &profile) {
    WaitAndCheck([&] {
        return agent_.DeleteProfileAsync(profile);
    });
}

template <typename Start>
auto VpnProfiles::Wait(Start start) const -> decltype(start().GetResults()) {
    using Clock = std::chrono::steady_clock;
    if (Clock::now() >= deadline_) throw PartoutError({Code::timeout});
    const auto operation = start();
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline_ - Clock::now());
    if (remaining.count() <= 0 ||
        operation.wait_for(remaining) == winrt::Windows::Foundation::AsyncStatus::Started) {
        operation.Cancel();
        throw PartoutError({Code::timeout});
    }
    return operation.GetResults();
}

template <typename Start> void VpnProfiles::WaitAndCheck(Start start) const {
    CheckResult(Wait(start));
}
} // namespace Partout::WinRT
