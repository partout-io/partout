// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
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
} // namespace

Tunnel::Tunnel(
    std::optional<std::wstring> package_family, std::string server_uri, std::string environment_prefix
) : package_family_(package_family ? std::move(*package_family)
                                 : Package::Current().Id().FamilyName().c_str()),
    server_uri_(std::move(server_uri)), environment_prefix_(std::move(environment_prefix)) {
    if (package_family_.empty() || server_uri_.empty() || environment_prefix_.empty())
        throw PartoutError({Code::invalidValue});
}

Tunnel::~Tunnel() {
    Unsubscribe();
}

void Tunnel::Subscribe(Handler handler) try {
    Unsubscribe();
    if (!handler) return;
    std::lock_guard lock(mutex_);
    handler_ = std::move(handler);
    Publish(NewDeadline(), true);
    poller_ = std::thread([this] {
        std::unique_lock lock(mutex_);
        while (!wake_.wait_for(lock, std::chrono::seconds(1), [this] { return !handler_; })) {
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
        std::lock_guard lock(mutex_);
        handler_ = {};
    }
    wake_.notify_one();
    if (poller_.joinable()) poller_.join();
}

void Tunnel::Publish(Deadline deadline, bool initial) {
    if (!handler_) return;
    std::optional<Observation> update;
    try {
        if (!initial && std::chrono::steady_clock::now() >= deadline) return;
        update = Read(deadline);
    } catch (...) {
        // A refresh timeout leaves the subscriber's last observation intact.
        if (!initial && FromCurrentException().Code().value == Code::timeout) return;
    }
    handler_(std::move(update));
}

BaseTunnel::Observation Tunnel::Read(Deadline deadline) const {
    const VpnProfiles profiles(package_family_, deadline);
    Observation update;
    for (const auto &[id, profile] : profiles.Profiles()) {
        try {
            Models::TunnelSnapshot snapshot{};
            snapshot.id = id;
            snapshot.status.value = DecodeStatus(profile.ConnectionStatus());
            snapshot.isEnabled = snapshot.status.value != Models::TunnelStatus::inactive;
            const auto environment = PersistentStore(environment_prefix_, id).Environment();
            snapshot.environment = environment.SnapshotEnvironment(snapshot.status);
            if (!snapshot.environment && snapshot.status.value == Models::TunnelStatus::active)
                snapshot.environment = InterfaceEnvironment(profile.ProfileName());
            update.snapshots.push_back(std::move(snapshot));
        } catch (...) {
            update.errors.emplace(id, FromCurrentException());
        }
    }
    return update;
}

void Tunnel::Change(const std::function<void(Deadline)> &operation) {
    std::lock_guard lock(mutex_);
    const auto deadline = NewDeadline();
    try {
        operation(deadline);
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
    Publish(deadline);
}

void Tunnel::Validate(const Profile &candidate, const std::vector<Profile> &profiles) const try {
    std::lock_guard lock(mutex_);
    std::vector<VpnProfiles::Entry> entries;
    entries.reserve(profiles.size());
    for (const auto &profile : profiles) entries.push_back(ToEntry(profile, server_uri_));
    VpnProfiles::Validate(ToEntry(candidate, server_uri_), entries);
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Prepare(const std::vector<Profile> &) {}

void Tunnel::Save(const Profile &profile) {
    Change([&](Deadline deadline) {
        const auto entry = ToEntry(profile, server_uri_);
        VpnProfiles::Validate(entry);
        VpnProfiles(package_family_, deadline).Save(entry);
    });
}

void Tunnel::Connect(const Profile &profile, std::optional<TunnelCredentials> credentials) {
    Change([&](Deadline deadline) {
        const auto entry = ToEntry(profile, server_uri_);
        VpnProfiles::Validate(entry);
        VpnProfiles native(package_family_, deadline);
        for (const auto &[id, other] : native.Profiles()) {
            const auto environment = PersistentStore(environment_prefix_, id).Environment();
            environment.RemoveEnvironmentValue(TunnelEnvironment::LastErrorCodeKey);
            if (id != entry.id && other.ConnectionStatus() != Status::Disconnected)
                native.Wait(native.DisconnectAsync(id));
        }
        const auto it = native.Profiles().find(entry.id);
        if (it != native.Profiles().end() && it->second.ConnectionStatus() == Status::Connected) return;
        native.Wait(native.ConnectAsync(entry, credentials));
    });
}

void Tunnel::Disconnect(const std::string &id) {
    Change([&](Deadline deadline) {
        VpnProfiles::Validate(id);
        VpnProfiles native(package_family_, deadline);
        const auto it = native.Profiles().find(id);
        if (it != native.Profiles().end() && it->second.ConnectionStatus() != Status::Disconnected)
            native.Wait(native.DisconnectAsync(id));
    });
}

void Tunnel::Remove(const std::string &id) {
    Change([&](Deadline deadline) {
        VpnProfiles::Validate(id);
        VpnProfiles(package_family_, deadline).Remove(id);
        PersistentStore(environment_prefix_, id).Clear();
    });
}

std::optional<TunnelEnvironment> Tunnel::Environment(const std::string &id) const try {
    std::lock_guard lock(mutex_);
    if (!VpnProfiles(package_family_, NewDeadline()).Profiles().contains(id)) return {};
    return PersistentStore(environment_prefix_, id).Environment();
} catch (...) {
    throw FromCurrentException();
}

std::map<std::string, TunnelEnvironment> Tunnel::AllEnvironments() const try {
    std::lock_guard lock(mutex_);
    const VpnProfiles native(package_family_, NewDeadline());
    std::map<std::string, TunnelEnvironment> result;
    for (const auto &[id, profile] : native.Profiles()) {
        result.emplace(id, PersistentStore(environment_prefix_, id).Environment());
    }
    return result;
} catch (...) {
    throw FromCurrentException();
}
}
