// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include <partout/shared/Log.h>
#include <condition_variable>
#include <utility>
#include "../shared/Errors.h"
#include "../shared/Helpers.h"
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

void CheckId(const std::string &id) {
    if (id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
}
} // namespace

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

    void Wait(std::unique_lock<std::mutex> &lock, const VpnProfiles &native,
              const VpnProfiles::Operation &operation, unsigned &pending) {
        std::optional<PartoutError> error;
        lock.unlock();
        try {
            native.Wait(operation);
        } catch (...) {
            error = FromCurrentException();
        }
        lock.lock();
        --pending;
        if (error && error->Code().value != Code::operationCancelled) failure = std::move(error);
        if (!refresh_at) refresh_at = std::chrono::steady_clock::now();
        wake.notify_all();
    }
};

Tunnel::Tunnel(
    std::optional<std::wstring> package_family, std::string profile_name,
    std::string server_uri, std::string environment_prefix, bool visible
) : package_family_(package_family ? std::move(*package_family)
                                 : Package::Current().Id().FamilyName().c_str()),
    profile_name_(std::move(profile_name)), server_uri_(std::move(server_uri)),
    store_(std::move(environment_prefix)), visible_(visible),
    notifications_(std::make_unique<Notifications>()) {
    if (package_family_.empty() || profile_name_.empty() || profile_name_.find('\0') != std::string::npos ||
        server_uri_.empty())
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
    const auto current = SelectedProfileId(profiles);
    if (!current) {
        last_logged_status_.reset();
        return update;
    }
    const auto &id = *current;
    const auto &profile = profiles.Profiles().at(profile_name_);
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
        const auto environment = store_.Environment(id);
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

std::optional<std::string> Tunnel::SelectedProfileId(const VpnProfiles &native) const {
    if (!native.Profiles().contains(profile_name_)) return {};
    return store_.ReadValue(SelectedProfileIdKey);
}

void Tunnel::SelectProfile(VpnProfiles &native, const std::string &id) const {
    const auto existing = native.Profiles().find(profile_name_);
    if (existing != native.Profiles().end() && existing->second.ConnectionStatus() != Status::Disconnected)
        throw PartoutError({Code::invalidValue});
    // All selections share one registration. Updating it can change its Windows network GUID.
    native.Save(profile_name_, server_uri_, visible_, /*skip_if_exists=*/true);
    store_.SetValue(SelectedProfileIdKey, id);
}

void Tunnel::Validate(const Profile &candidate, const std::vector<Profile> &profiles) const try {
    CheckId(candidate.id);
    if (candidate.name.empty() || candidate.name.find('\0') != std::string::npos)
        throw PartoutError({Code::invalidField});
    if (profiles.empty()) return;
    const auto name = winrt::to_hstring(candidate.name);
    for (const auto &profile : profiles) {
        if (profile.id != candidate.id && SameProfileName(name, winrt::to_hstring(profile.name)))
            throw PartoutError({Code::conflict});
    }
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Prepare(const std::vector<Profile> &) {}

void Tunnel::Save(const Profile &profile) {
    Validate(profile, {});
    std::lock_guard lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        SelectProfile(native, profile.id);
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
    Publish(deadline);
}

void Tunnel::DisconnectBeforeConnect(std::unique_lock<std::mutex> &lock, VpnProfiles &native,
                                     const std::string &target) {
    const auto current = SelectedProfileId(native);
    if (!current || *current == target) return;
    if (native.Profiles().at(profile_name_).ConnectionStatus() == Status::Disconnected) return;

    const auto disconnect = native.DisconnectAsync(profile_name_);
    if (!disconnect) return;
    notifications_->switching = true;
    PublishTransition(*current, Models::TunnelStatus::deactivating);
    lock.unlock();
    try {
        native.Wait(disconnect);
        lock.lock();
        native.Refresh();
        // Publish the old profile's final status before changing the selection.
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
    Validate(profile, {});
    std::unique_lock lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        DisconnectBeforeConnect(lock, native, profile.id);
        SelectProfile(native, profile.id);
        const auto environment = store_.Environment(profile.id);
        environment.RemoveEnvironmentValue(TunnelEnvironment::LastErrorCodeKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::ConnectionStatusKey);
        environment.RemoveEnvironmentValue(TunnelEnvironment::DataCountKey);
        Log::AppendDebug("Tunnel: connecting %s", Log::Sensitive(profile.id.c_str()));
        const auto operation = native.ConnectAsync(profile_name_, credentials);
        if (!operation) {
            Publish(deadline);
            return;
        }
        ++notifications_->pending_connects;
        PublishTransition(profile.id, Models::TunnelStatus::activating);
        notifications_->Wait(lock, native, operation, notifications_->pending_connects);
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
}

void Tunnel::Disconnect(const std::string &id) {
    CheckId(id);
    std::unique_lock lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    // Disconnect may interrupt a pending connection.
    if (notifications_->switching) throw PartoutError({Code::invalidValue});
    try {
        VpnProfiles native(package_family_, deadline);
        VpnProfiles::Operation operation{nullptr};
        if (SelectedProfileId(native) == id) {
            Log::AppendDebug("Tunnel: disconnecting %s", Log::Sensitive(id.c_str()));
            operation = native.DisconnectAsync(profile_name_);
        }
        if (!operation) {
            Publish(deadline);
            return;
        }
        ++notifications_->pending_disconnects;
        PublishTransition(id, Models::TunnelStatus::deactivating);
        notifications_->Wait(lock, native, operation, notifications_->pending_disconnects);
    } catch (...) {
        const auto error = FromCurrentException();
        if (error.Code().value != Code::timeout) Publish(deadline);
        throw error;
    }
}

void Tunnel::Remove(const std::string &id) {
    CheckId(id);
    std::lock_guard lock(notifications_->mutex);
    const auto deadline = NewDeadline();
    RequireIdle();
    try {
        VpnProfiles native(package_family_, deadline);
        if (store_.ReadValue(SelectedProfileIdKey) == id) {
            native.Remove(profile_name_);
            store_.SetValue(SelectedProfileIdKey, std::nullopt);
        }
        store_.Clear(id);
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
    if (SelectedProfileId(native) != id) return {};
    return store_.Environment(id);
} catch (...) {
    throw FromCurrentException();
}

std::map<std::string, TunnelEnvironment> Tunnel::AllEnvironments() const try {
    std::lock_guard lock(notifications_->mutex);
    const VpnProfiles native(package_family_, NewDeadline());
    std::map<std::string, TunnelEnvironment> result;
    if (const auto id = SelectedProfileId(native))
        result.emplace(*id, store_.Environment(*id));
    return result;
} catch (...) {
    throw FromCurrentException();
}
}
