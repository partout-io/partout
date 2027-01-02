// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "SessionRegistry.h"
#include "../shared/Errors.h"
#include <winrt/base.h>
#include <new>
#include <utility>

namespace Partout::WinRT {
Session::Session(SessionRegistry &registry, const SessionConfig &config, uint32_t id, VpnChannel const &vpn)
    : channel_id(id), registry_(registry), config_(config), vpn_(vpn) {}

void Session::CheckStarting() {
    std::lock_guard lock(mutex_);
    if (state_ != State::starting) throw winrt::hresult_canceled();
}

bool Session::WaitForClose(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [this] {
        return state_ == State::closed;
    });
}

void Session::WaitForStartup(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    const bool ready = changed_.wait_for(lock, timeout, [this] {
        return state_ == State::connected || state_ == State::failed || state_ == State::closed;
    });
    if (state_ == State::closed) throw winrt::hresult_canceled();
    if (!ready) throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    if (state_ == State::failed) throw PartoutError({Models::PartoutErrorCode::linkNotActive});
    state_ = State::running;
}

PartoutError Session::AbortStartup(std::exception_ptr reason) {
    bool interrupted;
    {
        std::lock_guard lock(mutex_);
        interrupted = std::exchange(state_, State::closed) == State::closed;
    }
    Finish();
    if (interrupted) throw winrt::hresult_canceled();
    const auto failure = PartoutError::ParseCode(failure_code_);
    return failure ? PartoutError::FromPair(*failure) : FromException(reason);
}

void Session::OnStatus(const Models::ConnectionStatus &status) noexcept {
    using Status = Models::ConnectionStatus;
    std::lock_guard lock(mutex_);
    // A graceful restart can publish more statuses before Connect wakes.
    if (state_ != State::starting && state_ != State::connecting) return;
    switch (status.value) {
    case Status::connecting:
        failure_code_.clear();
        state_ = State::connecting;
        return;
    case Status::connected:
        state_ = State::connected;
        break;
    case Status::disconnected:
        // Ignore the initial disconnected snapshot before dialing.
        if (state_ != State::connecting) return;
        state_ = State::failed;
        break;
    default:
        return;
    }
    changed_.notify_all();
}

void Session::OnLastError(const char *code) noexcept {
    if (!code) return;
    std::lock_guard lock(mutex_);
    if (state_ != State::starting && state_ != State::connecting) return;
    try {
        failure_code_ = code;
    } catch (...) {}
}

bool Session::OnCancel(const char *code) noexcept {
    std::lock_guard lock(mutex_);
    if (state_ == State::closed) return false;
    if (state_ == State::running) return true;
    try {
        if (code || failure_code_.empty()) failure_code_ = code ? code : "operationCancelled";
    } catch (...) {}
    state_ = State::failed;
    changed_.notify_all();
    return false;
}

bool Session::BeginDisconnect() noexcept {
    std::lock_guard lock(mutex_);
    if (state_ == State::closed) return false;
    if (std::exchange(state_, State::closed) == State::running) return true;
    changed_.notify_all();
    return false;
}

bool Session::IsRunning() {
    std::lock_guard lock(mutex_);
    return state_ == State::running;
}

bool Session::BeginRetire() noexcept {
    std::lock_guard lock(mutex_);
    if (state_ != State::running) return false;
    state_ = State::closed;
    return true;
}

// Reserve delivery before any daemon starts. Submitting an existing work
// item from the actor needs no allocation or fallible WinRT dispatch.
SessionRegistry::SessionRegistry(std::function<void(Session &)> finish)
    : finish_(std::move(finish)), work_(CreateThreadpoolWork(FinishCancellation, this, nullptr)) {
    if (!work_) throw std::bad_alloc();
}

SessionRegistry::~SessionRegistry() {
    Shutdown();
    CloseThreadpoolWork(work_);
}

SessionRegistry::Handle SessionRegistry::Find(uint32_t id) {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : it->second.session;
}

bool SessionRegistry::Insert(const Handle &session) {
    std::lock_guard lock(mutex_);
    if (closing_) return false;
    const auto result = sessions_.try_emplace(session->channel_id, Entry{session});
    if (result.second) return true;
    auto &entry = result.first->second;
    if (entry.pending || !entry.session->IsRunning()) return false;
    // Disconnect can cancel decoding without retiring the running session.
    entry.pending = session;
    return true;
}

bool SessionRegistry::ClaimProfile(const Handle &session, const std::string &profile_id) {
    const auto id = session->channel_id;
    Handle previous;
    {
        std::lock_guard lock(mutex_);
        const auto it = sessions_.find(id);
        if (closing_ || it == sessions_.end() || profile_id.empty()) return false;
        // Keep both profiles reserved until the old daemon has stopped.
        for (const auto &[key, other] : sessions_) {
            if (key != id && (other.profile_id == profile_id || other.pending_profile_id == profile_id)) return false;
        }
        auto &entry = it->second;
        if (entry.session == session && entry.profile_id.empty()) {
            entry.profile_id = profile_id;
            return true;
        }
        if (entry.pending != session) return false;
        session->CheckStarting();
        entry.pending_profile_id = profile_id;
        if (!entry.session->BeginRetire()) return false;
        previous = entry.session;
        entry.retiring_thread = std::this_thread::get_id();
    }
    finish_(*previous);
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(id);
    if (it == sessions_.end() || it->second.pending != session) return false;
    it->second = Entry{session, std::move(it->second.pending_profile_id)};
    return true;
}

void SessionRegistry::Remove(const Handle &session) {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(session->channel_id);
    if (it == sessions_.end()) return;
    if (it->second.pending == session) {
        it->second.pending.reset();
        it->second.pending_profile_id.clear();
    } else if (it->second.session == session) {
        sessions_.erase(it);
    }
}

SessionRegistry::Handle SessionRegistry::Disconnect(uint32_t id) {
    Handle session;
    {
        std::lock_guard lock(mutex_);
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return {};
        const auto &entry = it->second;
        // A synchronous Stop callback belongs to the retiring channel.
        // A concurrent cancellation must reach the pending Connect.
        if (entry.retiring_thread == std::this_thread::get_id()) return entry.session;
        session = entry.pending ? entry.pending : entry.session;
        // A canceled startup owns cleanup and removal until Connect unwinds.
        if (!session->BeginDisconnect()) return session;
    }
    finish_(*session);
    Remove(session);
    return session;
}

void SessionRegistry::Cancel(const Session &expected) noexcept {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(expected.channel_id);
    if (closing_ || it == sessions_.end() || it->second.session.get() != &expected) return;
    if (!it->second.session->BeginDisconnect()) return;
    it->second.cancel_pending = true;
    SubmitThreadpoolWork(work_);
}

void SessionRegistry::Shutdown() noexcept {
    {
        std::lock_guard lock(mutex_);
        if (closing_) return;
        closing_ = true;
    }
    WaitForThreadpoolWorkCallbacks(work_, FALSE);
    decltype(sessions_) closing;
    {
        std::lock_guard lock(mutex_);
        sessions_.swap(closing);
    }
    for (auto &item : closing) {
        auto &session = item.second.session;
        if (session->BeginDisconnect()) finish_(*session);
    }
}

void CALLBACK SessionRegistry::FinishCancellation(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept {
    auto &registry = *static_cast<SessionRegistry *>(context);
    Handle session;
    {
        std::lock_guard lock(registry.mutex_);
        for (auto &item : registry.sessions_) {
            auto &entry = item.second;
            if (!entry.cancel_pending) continue;
            entry.cancel_pending = false;
            session = entry.session;
            break;
        }
    }
    if (!session) return;
    // Finish drains the actor and destroys Channel. Its Stop may call
    // Disconnect synchronously, so retain the closed slot until it returns.
    registry.finish_(*session);
    registry.Remove(session);
}
} // namespace Partout::WinRT
