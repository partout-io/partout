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
constexpr auto active_interval = std::chrono::milliseconds(200);

void LogObservationError(const char *stage, const PartoutError &error, const char *id = nullptr) {
    const auto code = error.Code().ToString();
    const auto profile = id ? Log::Sensitive(id) : "-";
    try {
        if (error.reason) std::rethrow_exception(error.reason);
    } catch (const winrt::hresult_error &cause) {
        Log::AppendError("Tunnel: %s failed, profile=%s, Partout.%s, HRESULT=0x%08x",
                         stage, profile, code.c_str(), static_cast<unsigned int>(cause.code().value));
        return;
    } catch (...) {}
    Log::AppendError("Tunnel: %s failed, profile=%s, Partout.%s", stage, profile, code.c_str());
}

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
    last_logged_status_.reset();
    Publish(NewDeadline(), true);
    poller_ = std::thread([this] {
        std::unique_lock lock(notifications_->mutex);
        while (handler_) {
            const auto scheduled = notifications_->refresh_at;
            const auto pending = notifications_->pending_operations;
            const auto interval = pending ? active_interval : std::chrono::seconds(1);
            const auto next = scheduled.value_or(std::chrono::steady_clock::now() + interval);
            if (notifications_->wake.wait_until(lock, next, [&] {
                return !handler_ || notifications_->refresh_at != scheduled || notifications_->pending_operations != pending;
            })) continue;
            notifications_->refresh_at.reset();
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
        update = Read(deadline, initial);
        if (!update) return;
        update->failure = std::exchange(notifications_->failure, std::nullopt);
    } catch (...) {
        const auto error = FromCurrentException();
        LogObservationError(initial ? "initial observation" : "observation refresh", error);
        // A refresh timeout leaves the subscriber's last observation intact.
        if (!initial && error.Code().value == Code::timeout) return;
    }
    handler_(std::move(update));
}

std::optional<BaseTunnel::Observation> Tunnel::Read(Deadline deadline, bool initial) {
    const VpnProfiles profiles(package_family_, deadline);
    Observation update;
    const auto current = ProfileId(profiles, profile_name_);
    if (!current) {
        last_logged_status_.reset();
        return update;
    }
    const auto &id = *current;
    const auto &profile = profiles.Profiles().at(id);
    try {
        Models::TunnelSnapshot snapshot{};
        snapshot.id = id;
        Status status;
        try {
            status = profile.ConnectionStatus();
        } catch (const winrt::hresult_error &error) {
            // WinRT can invalidate the handle during a transition. Keep the last observation.
            if (!initial && error.code() == HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE)) {
                Log::AppendDebug("Tunnel: skipped status refresh (ERROR_INVALID_HANDLE)");
                return std::nullopt;
            }
            throw;
        }
        const auto value = static_cast<int>(status);
        if (!last_logged_status_ || last_logged_status_->first != id || last_logged_status_->second != value) {
            Log::AppendDebug("Tunnel: profile %s status %d", Log::Sensitive(id.c_str()), value);
            last_logged_status_.emplace(id, value);
        }
        snapshot.status.value = DecodeStatus(status);
        snapshot.isEnabled = status == Status::Connecting || status == Status::Connected;
        const auto environment = PersistentStore(environment_prefix_, id).Environment();
        snapshot.environment = environment.SnapshotEnvironment(snapshot.status);
        if (!snapshot.environment && snapshot.status.value == Models::TunnelStatus::active)
            snapshot.environment = InterfaceEnvironment(profile.ProfileName());
        update.snapshots.push_back(std::move(snapshot));
    } catch (...) {
        auto error = FromCurrentException();
        LogObservationError("profile snapshot", error, id.c_str());
        update.errors.emplace(id, std::move(error));
    }
    return update;
}

template <typename Start>
void Tunnel::Change(Start start, std::chrono::milliseconds delay) try {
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
    if (operation && delay.count() > 0) {
        notifications_->refresh_at = std::chrono::steady_clock::now() + delay;
    } else if (!failure || failure->Code().value != Code::timeout) {
        Publish(deadline);
    }
    if (operation) {
        ++notifications_->pending_operations;
        notifications_->wake.notify_one();
    }
    lock.unlock();

    // WinRT may invoke Completed inline.
    if (operation) {
        auto completed = [notifications = notifications_](const auto &result, auto status) {
            Log::AppendDebug("Tunnel: VPN operation completed (%d)", static_cast<int>(status));
            std::lock_guard lock(notifications->mutex);
            --notifications->pending_operations;
            try {
                if (status != winrt::Windows::Foundation::AsyncStatus::Canceled) CheckResult(result.GetResults());
            } catch (...) {
                notifications->failure = FromCurrentException();
            }
            if (!notifications->refresh_at) notifications->refresh_at = std::chrono::steady_clock::now();
            notifications->wake.notify_one();
        };
        try {
            operation.Completed(completed);
        } catch (...) {
            lock.lock();
            --notifications_->pending_operations;
            throw;
        }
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
            const auto status = native.Profiles().at(*current).ConnectionStatus();
            if (status != Status::Disconnected) {
                if (*current == profile.id) return nullptr;
                if (status != Status::Disconnecting) {
                    const auto disconnect = native.DisconnectAsync(*current);
                    Publish(deadline);
                    native.Wait(disconnect);
                }
                // SaveProfile checks the status on a fresh Windows profile.
                const auto &latest = refreshed.emplace(package_family_, deadline);
                if (ProfileId(latest, profile_name_) != current) throw PartoutError({Code::conflict});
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
    }, active_interval);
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
