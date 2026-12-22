// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/tunnel/Tunnel.h>
#include <algorithm>
#include <stdexcept>
#include <partout/PartoutError.h>

namespace Partout {
Tunnel::Tunnel(
    std::unique_ptr<TunnelStrategy> strategy,
    std::chrono::milliseconds handover_timeout
) : strategy_(std::move(strategy)), handover_timeout_(handover_timeout) {
    if (!strategy_) throw PartoutError({Models::PartoutErrorCode::invalidValue});
}

Tunnel::~Tunnel() = default;

std::vector<Models::TunnelSnapshot> Tunnel::Fetch() try {
    RequireActive();
    auto snapshots = strategy_->Fetch();
    std::map<std::string, TunnelEnvironment> environments;
    for (const auto &snapshot : snapshots) {
        if (auto environment = strategy_->Environment(snapshot.id)) {
            environments.emplace(snapshot.id, std::move(*environment));
        }
    }
    environments_ = std::move(environments);
    return snapshots;
} catch (...) {
    throw PartoutError::FromCurrentException();
}

std::map<std::string, PartoutError> Tunnel::ObservationErrors() const try {
    return strategy_->ObservationErrors();
} catch (...) {
    throw PartoutError::FromCurrentException();
}

std::optional<TunnelEnvironment> Tunnel::Environment(const std::string &id) const try {
    RequireActive();
    const auto it = environments_.find(id);
    if (it == environments_.end()) return std::nullopt;
    return it->second;
} catch (...) {
    throw PartoutError::FromCurrentException();
}

std::map<std::string, TunnelEnvironment> Tunnel::AllEnvironments() const try {
    RequireActive();
    return environments_;
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Validate(
    const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
) const try {
    RequireActive();
    strategy_->Validate(candidate, profiles);
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Prepare(const std::vector<Models::TaggedProfile> &profiles) try {
    RequireActive();
    // The snapshot is committed even if the native synchronization below fails.
    for (const auto &profile : profiles) strategy_->pending_removals_.erase(profile.id);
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
    strategy_->Prepare(profiles);
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Save(const Models::TaggedProfile &profile) try {
    RequireActive();
    if (strategy_->HandlesLiveSaves()) {
        if (pending_profile_ && pending_profile_->id == profile.id) pending_profile_ = profile;
        strategy_->pending_removals_.erase(profile.id);
        strategy_->Save(profile);
        return;
    }
    if (pending_profile_) throw PartoutError({Models::PartoutErrorCode::invalidValue});
    const auto tunnels = Fetch();
    if (const auto errors = ObservationErrors(); errors.count(profile.id))
        throw errors.at(profile.id);
    for (const auto &tunnel : tunnels) {
        if (tunnel.id == profile.id && (tunnel.isEnabled || tunnel.status.value != Models::TunnelStatus::inactive))
            throw PartoutError({Models::PartoutErrorCode::invalidValue});
    }
    strategy_->Save(profile);
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Connect(const Models::TaggedProfile &profile, std::optional<TunnelCredentials> credentials) try {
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
        strategy_->Disconnect(tunnel.id);
    }
    pending_profile_ = profile;
    pending_credentials_ = std::move(credentials);
    handover_started_ = std::chrono::steady_clock::now();
    Advance();
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Disconnect(const std::string &id) try {
    pending_profile_.reset();
    pending_credentials_.reset();
    RequireActive();
    strategy_->Disconnect(id);
} catch (...) {
    throw PartoutError::FromCurrentException();
}

void Tunnel::Remove(const std::string &id) try {
    RequireActive();
    if (pending_profile_ && pending_profile_->id == id) {
        pending_profile_.reset();
        pending_credentials_.reset();
    }
    // Let live strategies supersede pending saves before observation can fail.
    // Only a deferred disconnect belongs in Advance's retry queue.
    const bool inserted = strategy_->HandlesLiveSaves() && strategy_->pending_removals_.insert(id).second;
    std::vector<Models::TunnelSnapshot> tunnels;
    try {
        tunnels = Fetch();
    } catch (...) {
        if (inserted) strategy_->pending_removals_.erase(id);
        throw;
    }
    if (inserted) strategy_->pending_removals_.erase(id);
    if (const auto errors = ObservationErrors(); errors.count(id))
        throw errors.at(id);
    for (const auto &tunnel : tunnels) {
        if (tunnel.id != id || tunnel.status.value == Models::TunnelStatus::inactive) continue;
        if (tunnel.status.value != Models::TunnelStatus::deactivating) strategy_->Disconnect(id);
        // An accepted disconnect is not necessarily a completed disconnect.
        const auto current_tunnels = Fetch();
        if (const auto errors = ObservationErrors(); errors.count(id))
            throw errors.at(id);
        for (const auto &current : current_tunnels) {
            if (current.id == id && current.status.value != Models::TunnelStatus::inactive) {
                strategy_->pending_removals_.insert(id);
                return;
            }
        }
    }
    strategy_->Remove(id);
    environments_.erase(id);
    strategy_->pending_removals_.erase(id);
} catch (...) {
    throw PartoutError::FromCurrentException();
}

std::optional<std::string> Tunnel::PendingProfile() const {
    if (!pending_profile_) return {};
    return pending_profile_->id;
}

void Tunnel::Advance() try {
    // Remove erases completed IDs. Leave failed and unvisited IDs queued.
    const auto removals = strategy_->pending_removals_;
    for (const auto &id : removals) Remove(id);
    if (!pending_profile_) return;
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
        strategy_->Save(*pending_profile_);
        if (pending_credentials_) strategy_->ConnectWithCredentials(pending_profile_->id, *pending_credentials_);
        else strategy_->Connect(pending_profile_->id);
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

void Tunnel::Cancel() noexcept {
    canceled_.store(true);
    strategy_->Cancel();
}

void Tunnel::RequireActive() const {
    if (canceled_.load()) throw PartoutError({Models::PartoutErrorCode::operationCancelled});
}
}
