// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include "../shared/Coder.h"
#include "../shared/Errors.h"
#include "../shared/PersistentStore.h"
#include "../shared/Helpers.h"
#include <winrt/Windows.Networking.Vpn.h>
#include <algorithm>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Security.Credentials.h>
#include <chrono>
#include <thread>

namespace Partout::WinRT {
namespace {
namespace Vpn = winrt::Windows::Networking::Vpn;
using Status = Vpn::VpnManagementConnectionStatus;
using State = Models::TunnelStatus;
using Code = Models::PartoutErrorCode;
// A missing profile requests deletion. Release profile data as soon as the write succeeds.
using PendingProfiles = std::map<std::string, std::optional<Models::TaggedProfile>>;

void CheckCancellation(const std::atomic_bool &cancelled) {
    if (cancelled) throw PartoutError({Code::operationCancelled});
}

// Native cancellation is best effort. Never wait for the provider to acknowledge it.
template<class Start>
auto Run(const std::atomic_bool &cancelled, Start start, std::chrono::seconds timeout = std::chrono::seconds(60)) {
    CheckCancellation(cancelled);
    const auto operation = start();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    using AsyncStatus = winrt::Windows::Foundation::AsyncStatus;
    auto state = operation.Status();
    while (state == AsyncStatus::Started) {
        if (cancelled || std::chrono::steady_clock::now() >= deadline) {
            try {
                operation.Cancel();
            } catch (...) {
                // Preserve the original cancellation or deadline.
            }
            CheckCancellation(cancelled);
            throw PartoutError({Code::timeout});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        state = operation.Status();
    }
    CheckCancellation(cancelled);
    if (state == AsyncStatus::Canceled) throw PartoutError({Code::operationCancelled});
    return operation.GetResults();
}

bool NamesEqual(const winrt::hstring &a, const winrt::hstring &b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<Status> ReadConnectionStatus(const Vpn::VpnPlugInProfile &profile, std::optional<PartoutError> &error) {
    try {
        return profile.ConnectionStatus();
    } catch (...) {
        error = FromCurrentException();
        return {};
    }
}

void CheckNameOwner(const winrt::hstring &name, const winrt::hstring &existing, bool same_profile) {
    if (!same_profile && NamesEqual(name, existing)) throw PartoutError({Code::conflict});
}

struct Registration final {
    winrt::hstring name;
    std::optional<std::string> id;
    Vpn::VpnPlugInProfile plugin{nullptr};
};

// Keep all WinRT objects on the calling worker and within its apartment.
class Session final {
public:
    explicit Session(const std::atomic_bool &cancelled) : cancelled_(cancelled) {}

    std::vector<Registration> List() const {
        const auto profiles = Run(cancelled_, [&] {
            return agent_.GetProfilesAsync();
        });
        std::vector<Registration> entries;
        for (const auto &profile : profiles) {
            CheckCancellation(cancelled_);
            Registration item{profile.ProfileName(), {}, profile.try_as<Vpn::VpnPlugInProfile>()};
            if (item.plugin && item.plugin.VpnPluginPackageFamilyName() == family_) {
                item.id = Coder::DecodeId(item.plugin.CustomConfiguration());
            }
            // Registrations without a recognized ID still reserve their Windows VPN name.
            entries.push_back(std::move(item));
        }
        return entries;
    }

    void Delete(const Vpn::VpnPlugInProfile &profile) const {
        CheckResult(Run(cancelled_, [&] {
            return agent_.DeleteProfileAsync(profile);
        }));
    }

    void Apply(const std::string &id, const std::string &uri, const PendingProfiles &pending) {
        const auto &profile = pending.at(id);
        const auto name = profile ? winrt::to_hstring(profile->name) : winrt::hstring{};
        bool reassigned = false;
        Vpn::VpnPlugInProfile match{nullptr};
        std::vector<Vpn::VpnPlugInProfile> obsolete;
        if (!registrations_) registrations_ = List();
        for (const auto &entry : *registrations_) {
            if (profile && NamesEqual(name, entry.name)) {
                // Source names are unique. A different pending owner is being
                // renamed or deleted, so its Windows name can be reused.
                reassigned = entry.id != id;
                if (reassigned && (!entry.id || !pending.count(*entry.id)))
                    throw PartoutError({Code::conflict});
                match = entry.plugin;
            } else if (entry.id == id) {
                obsolete.push_back(entry.plugin);
            }
        }
        for (const auto &old : obsolete) {
            if (old.ConnectionStatus() != Status::Disconnected)
                throw PartoutError({Code::invalidValue});
        }
        if (profile) {
            const auto target = match && !reassigned ? match : Vpn::VpnPlugInProfile{};
            target.ProfileName(name);
            target.VpnPluginPackageFamilyName(family_);
            target.CustomConfiguration(Coder::EncodeId(profile->id));
            target.RememberCredentials(false);
            target.RequireVpnClientAppUI(true);
            const auto servers = target.ServerUris();
            servers.Clear();
            servers.Append(winrt::Windows::Foundation::Uri(winrt::to_hstring(uri)));
            CheckResult(Run(cancelled_, [&] {
                return match ? agent_.UpdateProfileFromObjectAsync(target) : agent_.AddProfileFromObjectAsync(target);
            }));
        }
        // Windows keys profiles by name. Retire the old name only after the new one exists.
        if (reassigned || !obsolete.empty()) registrations_.reset();
        for (const auto &old : obsolete) Delete(old);
    }

    void SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials) const {
        for (const auto &entry : List()) {
            if (entry.id != id) continue;
            const auto &profile = entry.plugin;
            if (!connect) {
                if (profile.ConnectionStatus() == Status::Disconnected) continue;
                CheckResult(Run(cancelled_, [&] {
                    return agent_.DisconnectProfileAsync(profile);
                }));
                continue;
            }
            CheckResult(Run(cancelled_, [&] {
                if (!credentials) return agent_.ConnectProfileAsync(profile);
                const winrt::Windows::Security::Credentials::PasswordCredential password(
                    entry.name, winrt::to_hstring(credentials->username), winrt::to_hstring(credentials->password)
                );
                return agent_.ConnectProfileWithPasswordCredentialAsync(profile, password);
            }, std::chrono::seconds(120)));
            return;
        }
        if (connect) throw PartoutError({Code::invalidValue});
    }

private:
    const std::atomic_bool &cancelled_;
    Apartment apartment_;
    winrt::hstring family_ = PackageFamily();
    Vpn::VpnManagementAgent agent_;
    std::optional<std::vector<Registration>> registrations_;
};
}

struct Tunnel::ProfileView final {
    std::map<std::string, winrt::hstring> names;
    PendingProfiles pending;

    void Prepare(const std::vector<Models::TaggedProfile> &profiles, const std::atomic_bool &cancelled) {
        ProfileView snapshot;
        snapshot.has_snapshot_ = true;
        for (const auto &profile : profiles) {
            CheckCancellation(cancelled);
            snapshot.Save(profile);
        }
        // Retry explicit deletions unless the snapshot restored the ID.
        for (const auto &[id, profile] : pending) {
            CheckCancellation(cancelled);
            if (!profile && !snapshot.names.count(id)) snapshot.pending.emplace(id, std::nullopt);
        }
        *this = std::move(snapshot);
    }

    bool Tracks(const std::string &id) const {
        return !has_snapshot_ || names.count(id) || pending.count(id);
    }

    void Save(const Models::TaggedProfile &profile) {
        ValidateId(profile.id);
        if (profile.name.empty() || profile.name.find('\0') != std::string::npos)
            throw PartoutError({Models::PartoutErrorCode::invalidField});
        const auto name = winrt::to_hstring(profile.name);
        for (const auto &[id, other] : names) {
            CheckNameOwner(name, other, id == profile.id);
        }
        names[profile.id] = name;
        pending.insert_or_assign(profile.id, profile);
    }

    void Remove(const std::string &id) {
        ValidateId(id);
        names.erase(id);
        pending.insert_or_assign(id, std::nullopt);
    }

private:
    static void ValidateId(const std::string &id) {
        if (id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos)
            throw PartoutError({Models::PartoutErrorCode::invalidField});
    }

    bool has_snapshot_ = false;
};

// With no requested ID, suppress failures. An empty ID reports the first
// failure, and a nonempty ID reports only its own. Cancellation always propagates.
void Tunnel::Synchronize(PendingProfiles &pending, const std::optional<std::string> &requested) {
    std::optional<Session> session;
    std::optional<PartoutError> failure;
    for (auto it = pending.begin(); it != pending.end();) {
        const auto &[id, profile] = *it;
        try {
            CheckCancellation(canceled_);
            if (!session) session.emplace(canceled_);
            session->Apply(id, server_uri_, pending);
            if (!profile) PersistentStore(environment_prefix_, id).Clear();
        } catch (...) {
            const auto error = FromCurrentException();
            if (error.Code().value == Models::PartoutErrorCode::operationCancelled) throw error;
            // A failed retry for another ID must not prevent this operation.
            if (requested && (*requested == id || (requested->empty() && !failure))) failure = error;
            ++it;
            continue;
        }
        it = pending.erase(it);
    }
    if (failure) throw *failure;
}

void Tunnel::SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials) try {
    CheckCancellation(canceled_);
    if (id.empty()) throw PartoutError({Code::invalidField});
    if (connect) Synchronize(view_->pending, id);
    Session(canceled_).SetConnection(id, connect, credentials);
    if (!connect) Synchronize(view_->pending, std::nullopt);
} catch (...) {
    throw FromCurrentException();
}

Tunnel::Tunnel(
    std::string server_uri, std::string environment_prefix, std::chrono::milliseconds handover_timeout
)
    : handover_timeout_(handover_timeout), view_(std::make_unique<ProfileView>()), server_uri_(std::move(server_uri)),
      environment_prefix_(std::move(environment_prefix)) {
    if (server_uri_.empty() || environment_prefix_.empty()) throw PartoutError({Code::invalidValue});
}

Tunnel::~Tunnel() = default;

void Tunnel::Validate(
    const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
) const try {
    CheckCancellation(canceled_);
    const auto name = winrt::to_hstring(candidate.name);
    for (const auto &profile : profiles) {
        CheckCancellation(canceled_);
        CheckNameOwner(name, winrt::to_hstring(profile.name), candidate.id == profile.id);
    }
} catch (...) {
    throw FromCurrentException();
}

std::optional<TunnelEnvironment> Tunnel::OpenEnvironment(const std::string &id) const {
    if (id.empty()) return {};
    return PersistentStore(environment_prefix_, id).Environment();
}

std::vector<Models::TunnelSnapshot> Tunnel::Fetch() try {
    CheckCancellation(canceled_);
    auto snapshots = ReadSnapshots();
    std::map<std::string, TunnelEnvironment> environments;
    for (const auto &snapshot : snapshots) {
        if (auto environment = OpenEnvironment(snapshot.id)) {
            environments.emplace(snapshot.id, std::move(*environment));
        }
    }
    environments_ = std::move(environments);
    return snapshots;
} catch (...) {
    throw FromCurrentException();
}

std::map<std::string, PartoutError> Tunnel::ObservationErrors() const try {
    return errors_;
} catch (...) {
    throw FromCurrentException();
}

std::optional<TunnelEnvironment> Tunnel::Environment(const std::string &id) const try {
    CheckCancellation(canceled_);
    const auto it = environments_.find(id);
    if (it == environments_.end()) return std::nullopt;
    return it->second;
} catch (...) {
    throw FromCurrentException();
}

std::map<std::string, TunnelEnvironment> Tunnel::AllEnvironments() const try {
    CheckCancellation(canceled_);
    return environments_;
} catch (...) {
    throw FromCurrentException();
}

// Supply the persisted snapshot at startup, then save or remove after each commit.
void Tunnel::Prepare(const std::vector<Models::TaggedProfile> &profiles) try {
    CheckCancellation(canceled_);
    // The snapshot is committed even if the native synchronization below fails.
    for (const auto &profile : profiles) pending_removals_.erase(profile.id);
    if (pending_profile_) {
        const auto target = std::find_if(profiles.begin(), profiles.end(), [&](const auto &profile) {
            return profile.id == pending_profile_->id;
        });
        if (target == profiles.end()) {
            pending_profile_.reset();
            pending_credentials_.reset();
            connection_requested_ = false;
            saw_connecting_ = false;
        } else {
            pending_profile_ = *target;
        }
    }
    view_->Prepare(profiles, canceled_);
    Synchronize(view_->pending, std::string{});
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Save(const Models::TaggedProfile &profile) try {
    CheckCancellation(canceled_);
    if (pending_profile_ && pending_profile_->id == profile.id) pending_profile_ = profile;
    pending_removals_.erase(profile.id);
    view_->Save(profile);
    Synchronize(view_->pending, profile.id);
} catch (...) {
    throw FromCurrentException();
}

State::eTunnelStatus Tunnel::StatusFor(
    const std::vector<Models::TunnelSnapshot> &snapshots, const std::string &id
) const {
    const auto errors = ObservationErrors();
    if (const auto error = errors.find(id); error != errors.end()) throw error->second;
    for (const auto &snapshot : snapshots) {
        if (snapshot.id == id) return snapshot.status.value;
    }
    return State::inactive;
}

void Tunnel::Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials) try {
    pending_profile_.reset();
    pending_credentials_.reset();
    connection_requested_ = false;
    saw_connecting_ = false;
    const auto tunnels = Fetch();
    if (StatusFor(tunnels, profile.id) == State::active) return;
    for (const auto &tunnel : tunnels) {
        if (tunnel.status.value == State::inactive || tunnel.status.value == State::deactivating) continue;
        SetConnection(tunnel.id, false);
    }
    pending_profile_ = profile;
    pending_credentials_ = std::move(credentials);
    handover_started_ = std::chrono::steady_clock::now();
    Advance();
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Disconnect(const std::string &id) try {
    pending_profile_.reset();
    pending_credentials_.reset();
    CheckCancellation(canceled_);
    SetConnection(id, false);
} catch (...) {
    throw FromCurrentException();
}

void Tunnel::Remove(const std::string &id) try {
    CheckCancellation(canceled_);
    if (pending_profile_ && pending_profile_->id == id) {
        pending_profile_.reset();
        pending_credentials_.reset();
    }
    view_->Remove(id);
    const auto status = StatusFor(Fetch(), id);
    if (status != State::inactive) {
        if (status != State::deactivating) SetConnection(id, false);
        if (StatusFor(Fetch(), id) != State::inactive) {
            pending_removals_.insert(id);
            return;
        }
    }
    Synchronize(view_->pending, id);
    environments_.erase(id);
    pending_removals_.erase(id);
} catch (...) {
    throw FromCurrentException();
}

std::optional<std::string> Tunnel::PendingProfile() const {
    if (!pending_profile_) return {};
    return pending_profile_->id;
}

// Poll to advance pending connection and removal operations.
void Tunnel::Advance() try {
    // Handover has its own deadline. Retry deferred deletions on idle polls.
    if (!pending_profile_) {
        std::optional<PartoutError> failure;
        const auto removals = pending_removals_;
        for (const auto &id : removals) {
            try {
                Remove(id);
            } catch (const PartoutError &error) {
                if (error.Code().value == Models::PartoutErrorCode::operationCancelled) throw;
                if (!failure) failure = error;
            }
        }
        if (failure) throw *failure;
        return;
    }
    const auto &id = pending_profile_->id;
    for (;;) {
        const auto tunnels = Fetch();
        const auto status = StatusFor(tunnels, id);
        if (connection_requested_) {
            if (status == State::active) {
                pending_profile_.reset();
                return;
            }
            if (status == State::activating) saw_connecting_ = true;
            if (saw_connecting_ && status == State::inactive) throw PartoutError({Code::linkNotActive});
        } else if (std::none_of(tunnels.begin(), tunnels.end(), [](const auto &tunnel) {
            return tunnel.status.value != State::inactive;
        })) {
            view_->Save(*pending_profile_);
            Synchronize(view_->pending, id);
            SetConnection(id, true, pending_credentials_ ? &*pending_credentials_ : nullptr);
            pending_credentials_.reset();
            connection_requested_ = true;
            handover_started_ = std::chrono::steady_clock::now();
            continue;
        }
        if (std::chrono::steady_clock::now() - handover_started_ >= handover_timeout_)
            throw PartoutError({Code::timeout});
        return;
    }
} catch (...) {
    pending_profile_.reset();
    pending_credentials_.reset();
    throw FromCurrentException();
}

std::vector<Models::TunnelSnapshot> Tunnel::ReadSnapshots() try {
    CheckCancellation(canceled_);
    const Session session(canceled_);
    std::vector<Models::TunnelSnapshot> snapshots;
    std::map<std::string, PartoutError> errors;
    std::map<std::string, size_t> indices;
    for (const auto &entry : session.List()) {
        CheckCancellation(canceled_);
        if (!entry.id || !view_->Tracks(*entry.id)) continue;
        std::optional<PartoutError> error;
        const auto status = ReadConnectionStatus(entry.plugin, error);
        if (!status) {
            if (error->Code().value == Code::operationCancelled) throw *error;
            errors.emplace(*entry.id, *error);
            continue;
        }
        Models::TunnelSnapshot snapshot{};
        snapshot.id = *entry.id;
        try {
            snapshot.status.value = Coder::DecodeStatus(*status);
        } catch (...) {
            errors.emplace(snapshot.id, FromCurrentException());
            continue;
        }
        snapshot.isEnabled = *status != Status::Disconnected;
        snapshot.environment = OpenEnvironment(snapshot.id)->SnapshotEnvironment(snapshot.status);
        if (!snapshot.environment && *status == Status::Connected) {
            snapshot.environment = InterfaceEnvironment(entry.name);
        }
        // A partially completed rename can leave both aliases. Keep the live one.
        const auto [it, inserted] = indices.emplace(snapshot.id, snapshots.size());
        if (inserted) snapshots.push_back(std::move(snapshot));
        else if (snapshot.isEnabled) snapshots[it->second] = std::move(snapshot);
    }
    errors_ = std::move(errors);
    return snapshots;
} catch (...) {
    throw FromCurrentException();
}
}
