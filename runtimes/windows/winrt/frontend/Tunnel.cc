// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include <partout/shared/Log.h>
#include <utility>
#include "../shared/Errors.h"
#include "../shared/Helpers.h"
#include "../shared/PersistentStore.h"
#include "VpnProfiles.h"
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Networking.Vpn.h>

namespace Partout::WinRT {
using winrt::Windows::ApplicationModel::Package;
using Code = Models::PartoutErrorCode;
using Profile = Models::TaggedProfile;
using Status = winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus;

namespace {
std::chrono::steady_clock::time_point NewDeadline() {
    return std::chrono::steady_clock::now() + std::chrono::seconds(5);
}

Models::TunnelStatus::eTunnelStatus DecodeStatus(Status status) {
    using Value = Models::TunnelStatus;
    switch (status) {
        case Status::Disconnected: return Value::inactive;
        case Status::Disconnecting: return Value::deactivating;
        case Status::Connecting: return Value::activating;
        case Status::Connected: return Value::active;
        default: throw PartoutError({Code::decoding});
    }
}

VpnProfiles::Entry ToEntry(const Profile &profile, const std::string &server_uri) {
    return {.id = profile.id, .name = profile.name, .uri = server_uri};
}

std::optional<std::string> ProfileId(const VpnProfiles &native, const std::string &name) {
    const auto expected = winrt::to_hstring(name);
    for (const auto &[id, profile] : native.Profiles()) {
        if (profile.ProfileName() == expected) return id;
    }
    return {};
}

void SaveProfile(VpnProfiles &native, const VpnProfiles::Entry &entry, const std::optional<std::string> &current) {
    if (current != entry.id && native.Profiles().contains(entry.id)) throw PartoutError({Code::conflict});
    if (!current) {
        native.Save(entry);
        return;
    }
    const auto &profile = native.Profiles().at(*current);
    if (profile.ConnectionStatus() != Status::Disconnected) throw PartoutError({Code::invalidValue});
    profile.CustomConfiguration(Coder::EncodeId(entry.id));
    const winrt::Windows::Networking::Vpn::VpnManagementAgent agent;
    native.Wait(agent.UpdateProfileFromObjectAsync(profile));
}
} // namespace

Tunnel::Tunnel(
    std::optional<std::wstring> package_family, std::string profile_name,
    std::string server_uri, std::string environment_prefix
) : package_family_(package_family ? std::move(*package_family)
                                 : Package::Current().Id().FamilyName().c_str()),
    profile_name_(std::move(profile_name)), server_uri_(std::move(server_uri)),
    environment_prefix_(std::move(environment_prefix)) {
    if (package_family_.empty() || profile_name_.empty() || profile_name_.find('\0') != std::string::npos ||
        server_uri_.empty() || environment_prefix_.empty())
        throw PartoutError({Code::invalidValue});
}

Tunnel::~Tunnel() {
    Unsubscribe();
}

void Tunnel::Subscribe(Handler handler) try {
    Unsubscribe();
    if (!handler) return;
    std::lock_guard lock(notifications_->mutex);
    handler_ = std::move(handler);
    Publish(NewDeadline(), true);
    poller_ = std::thread([this] {
        std::unique_lock lock(notifications_->mutex);
        while (handler_) {
            notifications_->wake.wait_for(lock, std::chrono::seconds(1), [this] {
                return !handler_ || notifications_->refresh;
            });
            if (!handler_) break;
            notifications_->refresh = false;
            try {
                Publish(NewDeadline());
            } catch (...) {
                // A throwing subscriber must not terminate the polling thread.
            }
        }
    });
} catch (...) {
    handler_ = {};
    throw FromCurrentException();
}

void Tunnel::Unsubscribe() {
    {
        std::lock_guard lock(notifications_->mutex);
        handler_ = {};
    }
    notifications_->wake.notify_one();
    if (poller_.joinable()) poller_.join();
}

void Tunnel::Publish(Deadline deadline, bool initial) {
    if (!handler_) return;
    std::optional<Observation> update;
    try {
        if (!initial && std::chrono::steady_clock::now() >= deadline) return;
        update = Read(deadline);
        update->failure = std::exchange(notifications_->failure, std::nullopt);
    } catch (...) {
        // A refresh timeout leaves the subscriber's last observation intact.
        if (!initial && FromCurrentException().Code().value == Code::timeout) return;
    }
    handler_(std::move(update));
}

BaseTunnel::Observation Tunnel::Read(Deadline deadline) const {
    const VpnProfiles profiles(package_family_, deadline);
    Observation update;
    const auto current = ProfileId(profiles, profile_name_);
    if (!current) return update;
    const auto &id = *current;
    const auto &profile = profiles.Profiles().at(id);
    try {
        Models::TunnelSnapshot snapshot{};
        snapshot.id = id;
        const auto status = profile.ConnectionStatus();
        Log::AppendDebug("Tunnel: profile %s status %d", Log::Sensitive(id.c_str()), static_cast<int>(status));
        snapshot.status.value = DecodeStatus(status);
        snapshot.isEnabled = status == Status::Connecting || status == Status::Connected;
        const auto environment = PersistentStore(environment_prefix_, id).Environment();
        snapshot.environment = environment.SnapshotEnvironment(snapshot.status);
        if (!snapshot.environment && snapshot.status.value == Models::TunnelStatus::active)
            snapshot.environment = InterfaceEnvironment(profile.ProfileName());
        update.snapshots.push_back(std::move(snapshot));
    } catch (...) {
        update.errors.emplace(id, FromCurrentException());
    }
    return update;
}

template <typename Start>
void Tunnel::Change(Start start) try {
    std::unique_lock lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    std::optional<VpnProfiles> native;
    VpnProfiles::Operation operation{nullptr};
    std::optional<PartoutError> failure;
    try {
        native.emplace(package_family_, deadline);
        operation = start(*native, deadline);
    } catch (...) {
        failure = FromCurrentException();
    }
    if (!failure || failure->Code().value != Code::timeout) Publish(deadline);
    lock.unlock();

    // WinRT may invoke Completed inline.
    if (operation) {
        operation.Completed([notifications = notifications_](const auto &result, auto status) {
            Log::AppendDebug("Tunnel: VPN operation completed (%d)", static_cast<int>(status));
            std::lock_guard lock(notifications->mutex);
            try {
                if (status != winrt::Windows::Foundation::AsyncStatus::Canceled) CheckResult(result.GetResults());
            } catch (...) {
                notifications->failure = FromCurrentException();
            }
            notifications->refresh = true;
            notifications->wake.notify_one();
        });
    }
    if (failure) throw *failure;
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Validate(const Profile &candidate, const std::vector<Profile> &profiles) const try {
    std::lock_guard lock(notifications_->mutex);
    std::vector<VpnProfiles::Entry> entries;
    entries.reserve(profiles.size());
    for (const auto &profile : profiles) entries.push_back(ToEntry(profile, server_uri_));
    VpnProfiles::Validate(ToEntry(candidate, server_uri_), entries);
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Prepare(const std::vector<Profile> &) {}

void Tunnel::Save(const Profile &profile) {
    VpnProfiles::Validate(ToEntry(profile, server_uri_));
    const VpnProfiles::Entry entry{.id = profile.id, .name = profile_name_, .uri = server_uri_};
    Change([&](VpnProfiles &native, Deadline) -> VpnProfiles::Operation {
        SaveProfile(native, entry, ProfileId(native, profile_name_));
        return nullptr;
    });
}

void Tunnel::Connect(const Profile &profile, std::optional<TunnelCredentials> credentials) {
    VpnProfiles::Validate(ToEntry(profile, server_uri_));
    Change([&](VpnProfiles &native, Deadline deadline) -> VpnProfiles::Operation {
        const auto current = ProfileId(native, profile_name_);
        std::optional<VpnProfiles> refreshed;
        if (current) {
            auto status = native.Profiles().at(*current).ConnectionStatus();
            if (*current == profile.id && status != Status::Disconnected) return nullptr;
            if (status == Status::Connecting || status == Status::Connected) {
                const auto disconnect = native.DisconnectAsync(*current);
                Publish(deadline);
                native.Wait(disconnect);
            }
            // The original enumeration can still report A's pre-disconnect status.
            while (status != Status::Disconnected) {
                const auto &latest = refreshed.emplace(package_family_, deadline);
                if (ProfileId(latest, profile_name_) != current) throw PartoutError({Code::conflict});
                status = latest.Profiles().at(*current).ConnectionStatus();
                if (status != Status::Disconnected) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        auto &profiles = refreshed ? *refreshed : native;
        VpnProfiles::Entry entry{.id = profile.id, .name = profile_name_, .uri = server_uri_};
        if (current != profile.id) {
            SaveProfile(profiles, entry, current);
            // This enumeration still indexes the updated object by its previous ID.
            if (current) entry.id = *current;
        }
        const auto environment = PersistentStore(environment_prefix_, profile.id).Environment();
        environment.RemoveEnvironmentValue(TunnelEnvironment::LastErrorCodeKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::ConnectionStatusKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::DataCountKey);
        Log::AppendDebug("Tunnel: connecting %s", Log::Sensitive(profile.id.c_str()));
        return profiles.ConnectAsync(entry, credentials);
    });
}

void Tunnel::Disconnect(const std::string &id) {
    VpnProfiles::Validate(id);
    Change([&](VpnProfiles &native, Deadline) -> VpnProfiles::Operation {
        if (ProfileId(native, profile_name_) != id) return nullptr;
        Log::AppendDebug("Tunnel: disconnecting %s", Log::Sensitive(id.c_str()));
        return native.DisconnectAsync(id);
    });
}

void Tunnel::Remove(const std::string &id) {
    VpnProfiles::Validate(id);
    Change([&](VpnProfiles &native, Deadline) -> VpnProfiles::Operation {
        if (ProfileId(native, profile_name_) == id) native.Remove(id);
        PersistentStore(environment_prefix_, id).Clear();
        return nullptr;
    });
}

std::optional<TunnelEnvironment> Tunnel::Environment(const std::string &id) const try {
    std::lock_guard lock(notifications_->mutex);
    const VpnProfiles native(package_family_, NewDeadline());
    if (ProfileId(native, profile_name_) != id) return {};
    return PersistentStore(environment_prefix_, id).Environment();
} catch (...) {
    throw FromCurrentException();
}

std::map<std::string, TunnelEnvironment> Tunnel::AllEnvironments() const try {
    std::lock_guard lock(notifications_->mutex);
    const VpnProfiles native(package_family_, NewDeadline());
    std::map<std::string, TunnelEnvironment> result;
    if (const auto id = ProfileId(native, profile_name_))
        result.emplace(*id, PersistentStore(environment_prefix_, *id).Environment());
    return result;
} catch (...) {
    throw FromCurrentException();
}
}
