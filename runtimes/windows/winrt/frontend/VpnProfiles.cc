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
    Refresh();
}

void VpnProfiles::Refresh() {
    CheckDeadline();
    const auto entries = WaitForResult(agent_.GetProfilesAsync());
    std::map<std::string, NativeProfile> owned;
    std::vector<winrt::hstring> other_names;
    for (const auto &entry : entries) {
        const auto plugin = entry.try_as<NativeProfile>();
        if (plugin && plugin.VpnPluginPackageFamilyName() == package_family_) {
            if (auto id = Coder::DecodeId(plugin.CustomConfiguration())) {
                if (!owned.emplace(*id, plugin).second) throw PartoutError({Code::conflict});
                continue;
            }
        }
        other_names.push_back(entry.ProfileName());
    }
    owned_.swap(owned);
    other_names_.swap(other_names);
}

void VpnProfiles::CheckId(const std::string &id) {
    if (id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
}

void VpnProfiles::CheckEntry(const Entry &entry) {
    CheckId(entry.id);
    if (entry.name.empty() || entry.name.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
}

void VpnProfiles::Validate(const Entry &candidate, const std::vector<Entry> &entries) {
    CheckEntry(candidate);
    if (entries.empty()) return;
    const auto name = winrt::to_hstring(candidate.name);
    for (const auto &entry : entries) {
        if (entry.id != candidate.id && SameName(name, winrt::to_hstring(entry.name)))
            throw PartoutError({Code::conflict});
    }
}

void VpnProfiles::Save(const Entry &entry, bool visible) {
    CheckEntry(entry);
    const auto name = winrt::to_hstring(entry.name);
    for (const auto &other : other_names_) {
        if (SameName(name, other)) throw PartoutError({Code::conflict});
    }
    for (const auto &[id, other] : owned_) {
        if (id != entry.id && SameName(name, other.ProfileName()))
            throw PartoutError({Code::conflict});
    }
    const auto old = owned_.find(entry.id);
    if (old != owned_.end() && old->second.ConnectionStatus() != Status::Disconnected)
        throw PartoutError({Code::invalidValue});
    const bool update = old != owned_.end() && SameName(name, old->second.ProfileName());
    const auto target = update ? old->second : NativeProfile{};
    target.ProfileName(name);
    target.VpnPluginPackageFamilyName(package_family_);
    target.CustomConfiguration(Coder::EncodeId(entry.id));
    target.RequireVpnClientAppUI(visible);
    target.RememberCredentials(false);
    const winrt::Windows::Foundation::Uri uri(winrt::to_hstring(entry.uri));
    target.ServerUris().Clear();
    target.ServerUris().Append(uri);
    // Delete first so a failed rename cannot leave two registrations with the same ID.
    if (!update && old != owned_.end()) Delete(old);
    CheckDeadline();
    Wait(update ? agent_.UpdateProfileFromObjectAsync(target) : agent_.AddProfileFromObjectAsync(target));
    owned_.insert_or_assign(entry.id, target);
}

void VpnProfiles::UpdateId(const std::string &current, const std::string &id, bool visible) {
    CheckId(id);
    if (current != id && owned_.contains(id)) throw PartoutError({Code::conflict});
    const auto &profile = owned_.at(current);
    CheckDeadline();
    profile.CustomConfiguration(Coder::EncodeId(id));
    profile.RequireVpnClientAppUI(visible);
    Wait(agent_.UpdateProfileFromObjectAsync(profile));
    if (current != id) {
        owned_.emplace(id, profile);
        owned_.erase(current);
    }
}

VpnProfiles::Operation VpnProfiles::ConnectAsync(
    const Entry &entry, const std::optional<TunnelCredentials> &credentials, bool visible
) {
    if (!owned_.contains(entry.id)) Save(entry, visible);
    const auto &profile = owned_.at(entry.id);
    CheckDeadline();
    if (!credentials) return agent_.ConnectProfileAsync(profile);
    const winrt::Windows::Security::Credentials::PasswordCredential cred(
        profile.ProfileName(), winrt::to_hstring(credentials->username), winrt::to_hstring(credentials->password)
    );
    return agent_.ConnectProfileWithPasswordCredentialAsync(profile, cred);
}

VpnProfiles::Operation VpnProfiles::DisconnectAsync(const std::string &id) {
    const auto it = owned_.find(id);
    if (it == owned_.end()) return nullptr;
    CheckDeadline();
    return agent_.DisconnectProfileAsync(it->second);
}

void VpnProfiles::Remove(const std::string &id) {
    const auto it = owned_.find(id);
    if (it == owned_.end()) return;
    if (it->second.ConnectionStatus() != Status::Disconnected) Wait(DisconnectAsync(id));
    Delete(it);
}

void VpnProfiles::Delete(std::map<std::string, NativeProfile>::const_iterator it) {
    CheckDeadline();
    Wait(agent_.DeleteProfileAsync(it->second));
    owned_.erase(it);
}

bool VpnProfiles::SameName(const winrt::hstring &lhs, const winrt::hstring &rhs) {
    return CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void VpnProfiles::CheckDeadline() const {
    if (std::chrono::steady_clock::now() >= deadline_) throw PartoutError({Code::timeout});
}

template <typename Async>
auto VpnProfiles::WaitForResult(const Async &operation) const -> decltype(operation.GetResults()) {
    using Clock = std::chrono::steady_clock;
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline_ - Clock::now());
    if (remaining.count() <= 0 ||
        operation.wait_for(remaining) == winrt::Windows::Foundation::AsyncStatus::Started) {
        operation.Cancel();
        throw PartoutError({Code::timeout});
    }
    return operation.GetResults();
}

void VpnProfiles::Wait(const Operation &operation) const {
    if (operation) CheckResult(WaitForResult(operation));
}
} // namespace Partout::WinRT
