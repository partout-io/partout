// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include <partout/shared/Log.h>
#include <condition_variable>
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

std::optional<std::string> DisconnectedProfileId(const VpnProfiles &native, const std::string &name) {
    const auto id = ProfileId(native, name);
    if (id && native.Profiles().at(*id).ConnectionStatus() != Status::Disconnected)
        throw PartoutError({Code::invalidValue});
    return id;
}

void SaveProfile(VpnProfiles &native, const VpnProfiles::Entry &entry, const std::optional<std::string> &current) {
    if (current) return native.UpdateId(*current, entry.id);
    if (native.Profiles().contains(entry.id)) throw PartoutError({Code::conflict});
    native.Save(entry);
}
} // namespace

// Completion callbacks may outlive Tunnel. They only notify the poller.
struct Tunnel::Notifications final {
    std::mutex mutex;
    std::condition_variable wake;
    unsigned pending_connects = 0;
    unsigned pending_disconnects = 0;
    bool switching = false;
    bool Disconnecting() const { return switching || pending_disconnects != 0; }
    bool Busy() const { return Disconnecting() || pending_connects != 0; }
    std::optional<Deadline> refresh_at;
    std::optional<PartoutError> failure;
};

Tunnel::Tunnel(
    std::optional<std::wstring> package_family, std::string profile_name,
    std::string server_uri, std::string environment_prefix
) : package_family_(package_family ? std::move(*package_family)
                                 : Package::Current().Id().FamilyName().c_str()),
    profile_name_(std::move(profile_name)), server_uri_(std::move(server_uri)),
    environment_prefix_(std::move(environment_prefix)),
    notifications_(std::make_shared<Notifications>()) {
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
            const auto pending = notifications_->Busy();
            const auto interval = pending ? active_interval : std::chrono::seconds(1);
            const auto next = scheduled.value_or(std::chrono::steady_clock::now() + interval);
            if (notifications_->wake.wait_until(lock, next, [&] {
                return !handler_ || notifications_->refresh_at != scheduled || notifications_->Busy() != pending;
            })) continue;
            notifications_->refresh_at.reset();
            Publish(NewDeadline());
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
    notifications_->wake.notify_all();
    if (poller_.joinable()) poller_.join();
}

void Tunnel::Publish(Deadline deadline, bool initial) {
    if (!handler_) return;
    try {
        if (!initial && std::chrono::steady_clock::now() >= deadline) return;
        Publish(VpnProfiles(package_family_, deadline), initial);
    } catch (...) {
        const auto error = FromCurrentException();
        LogObservationError(initial ? "initial observation" : "observation refresh", error);
        // A refresh timeout leaves the subscriber's last observation intact.
        if (!initial && error.Code().value == Code::timeout) return;
        Deliver(std::nullopt);
    }
}

void Tunnel::Publish(const VpnProfiles &profiles, bool initial) {
    if (!handler_) return;
    auto update = Read(profiles, initial);
    if (!update) return;
    update->failure = std::exchange(notifications_->failure, std::nullopt);
    Deliver(std::move(update));
}

void Tunnel::PublishTransition(const std::string &id, Models::TunnelStatus::eTunnelStatus status) try {
    notifications_->refresh_at = std::chrono::steady_clock::now() + active_interval;
    notifications_->wake.notify_all();
    Observation update;
    auto &snapshot = update.snapshots.emplace_back();
    snapshot.id = id;
    snapshot.status.value = status;
    snapshot.isEnabled = status == Models::TunnelStatus::activating;
    Deliver(std::move(update));
} catch (...) {
    // The native operation has started and still needs its completion handler.
    Log::AppendError("Tunnel: failed to publish transition");
}

void Tunnel::Deliver(std::optional<Observation> update) {
    if (!handler_) return;
    if (update) update->busy = notifications_->Busy();
    try {
        handler_(std::move(update));
    } catch (...) {
        // A subscriber must not interrupt polling or native completion registration.
        Log::AppendError("Tunnel: observation handler threw");
    }
}

std::optional<BaseTunnel::Observation> Tunnel::Read(const VpnProfiles &profiles, bool initial) {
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
        snapshot.isEnabled = status == Status::Connecting || status == Status::Connected;
        // WinRT can still report the previous state after accepting a disconnect.
        if (snapshot.isEnabled && notifications_->Disconnecting()) return std::nullopt;
        const auto value = static_cast<int>(status);
        if (!last_logged_status_ || last_logged_status_->first != id || last_logged_status_->second != value) {
            Log::AppendDebug("Tunnel: profile %s status %d", Log::Sensitive(id.c_str()), value);
            last_logged_status_.emplace(id, value);
        }
        snapshot.status.value = DecodeStatus(status);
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

void Tunnel::RequireIdle() const {
    if (notifications_->Busy()) throw PartoutError({Code::invalidValue});
}

// Register after unlocking: WinRT may invoke Completed inline.
void Tunnel::ObserveCompletion(const auto &operation, unsigned &pending) try {
    operation.Completed([notifications = notifications_, &pending](const auto &result, auto status) {
        Log::AppendDebug("Tunnel: VPN operation completed (%d)", static_cast<int>(status));
        std::lock_guard lock(notifications->mutex);
        --pending;
        try {
            if (status != winrt::Windows::Foundation::AsyncStatus::Canceled) CheckResult(result.GetResults());
        } catch (...) {
            notifications->failure = FromCurrentException();
        }
        if (!notifications->refresh_at) notifications->refresh_at = std::chrono::steady_clock::now();
        notifications->wake.notify_all();
    });
} catch (...) {
    std::lock_guard lock(notifications_->mutex);
    --pending;
    notifications_->refresh_at = std::chrono::steady_clock::now();
    notifications_->wake.notify_all();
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
    std::lock_guard lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        SaveProfile(native, entry, DisconnectedProfileId(native, profile_name_));
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
    Publish(deadline);
}

void Tunnel::DisconnectBeforeConnect(std::unique_lock<std::mutex> &lock, VpnProfiles &native,
                                     const std::string &target) {
    const auto current = ProfileId(native, profile_name_);
    if (!current || *current == target) return;
    if (native.Profiles().contains(target)) throw PartoutError({Code::conflict});
    if (native.Profiles().at(*current).ConnectionStatus() == Status::Disconnected) return;

    const auto disconnect = native.DisconnectAsync(*current);
    if (!disconnect) return;
    notifications_->switching = true;
    PublishTransition(*current, Models::TunnelStatus::deactivating);
    lock.unlock();
    try {
        native.Wait(disconnect);
        lock.lock();
        native.Refresh();
        // Publish the old profile's final status before replacing its ID.
        Publish(native);
    } catch (...) {
        if (!lock.owns_lock()) lock.lock();
        notifications_->switching = false;
        notifications_->wake.notify_all();
        throw;
    }
    notifications_->switching = false;
}

void Tunnel::Connect(const Profile &profile, std::optional<TunnelCredentials> credentials) {
    VpnProfiles::Validate(ToEntry(profile, server_uri_));
    std::unique_lock lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        DisconnectBeforeConnect(lock, native, profile.id);
        const auto current = DisconnectedProfileId(native, profile_name_);
        const VpnProfiles::Entry entry{.id = profile.id, .name = profile_name_, .uri = server_uri_};
        if (current != profile.id) SaveProfile(native, entry, current);
        const auto environment = PersistentStore(environment_prefix_, profile.id).Environment();
        environment.RemoveEnvironmentValue(TunnelEnvironment::LastErrorCodeKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::ConnectionStatusKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::DataCountKey);
        Log::AppendDebug("Tunnel: connecting %s", Log::Sensitive(profile.id.c_str()));
        const auto operation = native.ConnectAsync(entry, credentials);
        if (!operation) {
            Publish(deadline);
            return;
        }
        ++notifications_->pending_connects;
        PublishTransition(profile.id, Models::TunnelStatus::activating);
        lock.unlock();
        ObserveCompletion(operation, notifications_->pending_connects);
    } catch (...) {
        if (!lock.owns_lock()) throw;
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
}

void Tunnel::Disconnect(const std::string &id) {
    VpnProfiles::Validate(id);
    std::unique_lock lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    // Disconnect may interrupt a pending connection.
    if (notifications_->switching) throw PartoutError({Code::invalidValue});
    try {
        VpnProfiles native(package_family_, deadline);
        VpnProfiles::Operation operation{nullptr};
        if (ProfileId(native, profile_name_) == id) {
            Log::AppendDebug("Tunnel: disconnecting %s", Log::Sensitive(id.c_str()));
            operation = native.DisconnectAsync(id);
        }
        if (!operation) {
            Publish(deadline);
            return;
        }
        ++notifications_->pending_disconnects;
        PublishTransition(id, Models::TunnelStatus::deactivating);
        lock.unlock();
        ObserveCompletion(operation, notifications_->pending_disconnects);
    } catch (...) {
        if (!lock.owns_lock()) throw;
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
}

void Tunnel::Remove(const std::string &id) {
    VpnProfiles::Validate(id);
    std::lock_guard lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        if (ProfileId(native, profile_name_) == id) native.Remove(id);
        PersistentStore(environment_prefix_, id).Clear();
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
    Publish(deadline);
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
