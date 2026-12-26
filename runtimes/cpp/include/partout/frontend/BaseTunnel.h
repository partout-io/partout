// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/PartoutError.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/TunnelEnvironment.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace Partout {
// Owns registration, connection handover, and pending activation. Snapshots use
// the same runtime models as the Apple and Android tunnel facades.
class BaseTunnel {
public:
    // Default wait for each observed disconnect/connect phase when switching tunnels.
    static constexpr auto HandoverTimeout = std::chrono::seconds(60);

    // Call from a serialized background executor. Cancel may run concurrently.
    explicit BaseTunnel(std::chrono::milliseconds handover_timeout = HandoverTimeout)
        : handover_timeout_(handover_timeout) {}
    virtual ~BaseTunnel() = default;

    std::vector<Models::TunnelSnapshot> Fetch() try {
        RequireActive();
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
        throw PartoutError::FromCurrentException();
    }

    std::map<std::string, PartoutError> ObservationErrors() const try {
        return ReadErrors();
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    std::optional<TunnelEnvironment> Environment(const std::string &id) const try {
        RequireActive();
        const auto it = environments_.find(id);
        if (it == environments_.end()) return std::nullopt;
        return it->second;
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    std::map<std::string, TunnelEnvironment> AllEnvironments() const try {
        RequireActive();
        return environments_;
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Validate(
        const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
    ) const try {
        RequireActive();
        CheckProfile(candidate, profiles);
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    // Supply the persisted snapshot at startup, then save or remove after each commit.
    void Prepare(const std::vector<Models::TaggedProfile> &profiles) try {
        RequireActive();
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
        PrepareProfiles(profiles);
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Save(const Models::TaggedProfile &profile) try {
        RequireActive();
        if (pending_profile_ && pending_profile_->id == profile.id) pending_profile_ = profile;
        pending_removals_.erase(profile.id);
        SaveProfile(profile);
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials = {}) try {
        pending_profile_.reset();
        pending_credentials_.reset();
        connection_requested_ = false;
        saw_connecting_ = false;
        const auto tunnels = Fetch();
        const auto errors = ObservationErrors();
        if (const auto failure = errors.find(profile.id); failure != errors.end())
            throw failure->second;
        for (const auto &tunnel : tunnels) {
            if (tunnel.id == profile.id && tunnel.status.value == Models::TunnelStatus::active) return;
        }
        for (const auto &tunnel : tunnels) {
            if (tunnel.status.value == Models::TunnelStatus::inactive || tunnel.status.value == Models::TunnelStatus::deactivating) continue;
            StopConnection(tunnel.id);
        }
        pending_profile_ = profile;
        pending_credentials_ = std::move(credentials);
        handover_started_ = std::chrono::steady_clock::now();
        Advance();
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Disconnect(const std::string &id) try {
        pending_profile_.reset();
        pending_credentials_.reset();
        RequireActive();
        StopConnection(id);
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Remove(const std::string &id) try {
        RequireActive();
        if (pending_profile_ && pending_profile_->id == id) {
            pending_profile_.reset();
            pending_credentials_.reset();
        }
        WillRemove(id);
        const auto tunnels = Fetch();
        if (const auto errors = ObservationErrors(); errors.count(id))
            throw errors.at(id);
        for (const auto &tunnel : tunnels) {
            if (tunnel.id != id || tunnel.status.value == Models::TunnelStatus::inactive) continue;
            if (tunnel.status.value != Models::TunnelStatus::deactivating) StopConnection(id);
            // An accepted disconnect is not necessarily a completed disconnect.
            const auto current_tunnels = Fetch();
            if (const auto errors = ObservationErrors(); errors.count(id))
                throw errors.at(id);
            for (const auto &current : current_tunnels) {
                if (current.id == id && current.status.value != Models::TunnelStatus::inactive) {
                    pending_removals_.insert(id);
                    return;
                }
            }
        }
        DeleteProfile(id);
        environments_.erase(id);
        pending_removals_.erase(id);
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    std::optional<std::string> PendingProfile() const {
        if (!pending_profile_) return {};
        return pending_profile_->id;
    }

    // Poll to advance pending connection and removal operations.
    void Advance() try {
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
        try {
            const auto tunnels = Fetch();
            const auto errors = ObservationErrors();
            if (const auto failure = errors.find(pending_profile_->id); failure != errors.end())
                throw failure->second;
            if (connection_requested_) {
                const auto target = std::find_if(tunnels.begin(), tunnels.end(), [&](const auto &tunnel) {
                    return tunnel.id == pending_profile_->id;
                });
                if (target != tunnels.end() && target->status.value == Models::TunnelStatus::active) {
                    pending_profile_.reset();
                    pending_credentials_.reset();
                    return;
                }
                if (target != tunnels.end() && target->status.value == Models::TunnelStatus::activating) saw_connecting_ = true;
                if (saw_connecting_ && (target == tunnels.end() || target->status.value == Models::TunnelStatus::inactive))
                    throw PartoutError({Models::PartoutErrorCode::linkNotActive});
                if (std::chrono::steady_clock::now() - handover_started_ >= handover_timeout_)
                    throw PartoutError({Models::PartoutErrorCode::timeout});
                return;
            }
            const bool active = std::any_of(tunnels.begin(), tunnels.end(), [](const auto &tunnel) {
                return tunnel.status.value != Models::TunnelStatus::inactive;
            });
            if (active) {
                if (std::chrono::steady_clock::now() - handover_started_ >= handover_timeout_)
                    throw PartoutError({Models::PartoutErrorCode::timeout});
                return;
            }
            // Wait for observed connections; unavailable registrations are neither
            // treated as disconnected nor selected for automatic disconnection.
            SaveProfile(*pending_profile_);
            if (pending_credentials_) StartWithCredentials(pending_profile_->id, *pending_credentials_);
            else StartConnection(pending_profile_->id);
            pending_credentials_.reset();
            connection_requested_ = true;
            handover_started_ = std::chrono::steady_clock::now();
            Advance();
        } catch (...) {
            pending_profile_.reset();
            pending_credentials_.reset();
            throw;
        }
    } catch (...) {
        throw PartoutError::FromCurrentException();
    }

    void Cancel() noexcept {
        canceled_.store(true);
        OnCancel();
    }

protected:
    std::atomic_bool canceled_{false};

private:
    void RequireActive() const {
        if (canceled_.load()) throw PartoutError({Models::PartoutErrorCode::operationCancelled});
    }

    virtual std::vector<Models::TunnelSnapshot> ReadSnapshots() = 0;
    virtual std::map<std::string, PartoutError> ReadErrors() const {
        return {};
    }

    // Check platform constraints before persistence without changing registrations.
    virtual void CheckProfile(const Models::TaggedProfile &, const std::vector<Models::TaggedProfile> &) const {}

    virtual void PrepareProfiles(const std::vector<Models::TaggedProfile> &profiles) {
        for (const auto &profile : profiles) SaveProfile(profile);
    }

    virtual void SaveProfile(const Models::TaggedProfile &profile) = 0;
    virtual void StartConnection(const std::string &id) = 0;
    virtual void StartWithCredentials(const std::string &, const TunnelCredentials &) {
        throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
    }
    virtual void StopConnection(const std::string &id) = 0;
    virtual void DeleteProfile(const std::string &id) = 0;

    // Environments may outlive the tunnel and must own their lookup context.
    virtual std::optional<TunnelEnvironment> OpenEnvironment(const std::string &) const {
        return std::nullopt;
    }

    virtual void OnCancel() noexcept {}

    // Record a committed deletion before observation. Native removal waits for disconnection.
    virtual void WillRemove(const std::string &) {}

    std::optional<Models::TaggedProfile> pending_profile_;
    std::optional<TunnelCredentials> pending_credentials_;
    std::map<std::string, TunnelEnvironment> environments_;
    std::set<std::string> pending_removals_;
    bool connection_requested_ = false;
    bool saw_connecting_ = false;
    std::chrono::steady_clock::time_point handover_started_;
    std::chrono::milliseconds handover_timeout_;
};
}
