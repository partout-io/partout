// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <windows.h>
#include "Channel.h"
#include "NetworkMonitor.h"
#include "../shared/PersistentStore.h"
#include <partout.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <partout/shared/TunnelCredentials.h>
#include <partout/shared/PartoutError.h>
#include <partout/models/ConnectionStatus.h>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

namespace Partout::WinRT {
class SessionRegistry;

struct SessionConfig final {
    Runtime::DaemonOptions daemon_options;
    std::string environment_prefix;
    VpnChannelRuntime::ControllerOptionsLoader load_controller_options;
    VpnChannelRuntime::ProfileLoader load_profile;
    VpnChannelRuntime::ErrorLocalizer localize;
};

// The connecting thread owns teardown until WaitForStartup succeeds.
// The registry may call BeginDisconnect and BeginRetire under its lock.
class Session final {
public:
    using VpnChannel = winrt::Windows::Networking::Vpn::VpnChannel;

    static bool ConfigureSockets(
        void *ctx,
        const partout_reachability *reachability,
        const partout_socket_descriptor *sockets,
        size_t count
    ) noexcept;

    Session(SessionRegistry &registry, const SessionConfig &config, uint32_t id, VpnChannel const &vpn);
    const uint32_t channel_id;
    void Connect(const std::string &profile_id);
    void Finish() noexcept;
    void Encapsulate(winrt::Windows::Networking::Vpn::VpnPacketBufferList const &packets);

    void CheckStarting();
    bool WaitForClose(std::chrono::milliseconds timeout);
    void WaitForStartup(std::chrono::milliseconds timeout);
    PartoutError AbortStartup(std::exception_ptr reason);
    void OnStatus(const Models::ConnectionStatus &status) noexcept;
    void OnLastError(const char *code) noexcept;
    bool OnCancel(const char *code) noexcept;
    bool BeginDisconnect() noexcept;
    bool IsRunning();
    bool BeginRetire() noexcept;

private:
    void StartDaemon(const std::string &profile_id);
    TunnelCredentials Credentials(bool needs_otp);
    partout_daemon_bindings Bindings() noexcept;
    void SetDelegate(const partout_controller_delegate *delegate);
    void Report(const Models::PartoutErrorPair &error) noexcept;

    SessionRegistry &registry_;
    const SessionConfig &config_;
    const VpnChannel vpn_;
    Models::TunnelControllerOptions controller_options_{};
    partout_daemon daemon_ = nullptr;
    std::optional<PersistentStore> store_;
    std::optional<NetworkMonitor> monitor_;
    std::mutex packet_mutex_;
    std::unique_ptr<Channel> channel_;

    enum class State { starting, connecting, connected, running, failed, closed };
    std::mutex mutex_;
    std::condition_variable changed_;
    State state_ = State::starting;
    std::string failure_code_;
};

// Borrowers keep the session alive without holding the registry lock across
// daemon calls or VpnChannel.Stop, which can reenter the plugin.
class SessionRegistry final {
public:
    using Handle = std::shared_ptr<Session>;

    explicit SessionRegistry(std::function<void(Session &)> finish = &Session::Finish);
    ~SessionRegistry();

    Handle Find(uint32_t id);
    bool Insert(const Handle &session);
    bool ClaimProfile(const Handle &session, const std::string &profile);
    void Remove(const Handle &session);
    Handle Disconnect(uint32_t id);
    void Cancel(const Session &expected) noexcept;
    void Shutdown() noexcept;

private:
    static void CALLBACK FinishCancellation(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept;

    struct Entry final {
        Handle session;
        std::string profile{};
        Handle pending{};
        std::string pending_profile{};
        std::thread::id retiring_thread{};
        bool cancel_pending = false;
    };

    std::mutex mutex_;
    bool closing_ = false;
    std::unordered_map<uint32_t, Entry> sessions_;
    const std::function<void(Session &)> finish_;
    const PTP_WORK work_;
};
} // namespace Partout::WinRT
