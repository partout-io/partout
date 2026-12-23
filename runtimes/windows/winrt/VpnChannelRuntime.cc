// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.h>
#include <partout/extensions/ProfileExtensions.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <partout.h>
#include <partout/Json.h>
#include <partout/Log.h>
#include "backend/Channel.h"
#include "backend/Errors.h"
#include "backend/NetworkMonitor.h"
#include "backend/NetworkSettings.h"
#include "backend/PersistentStore.h"
#include "backend/Platform.h"
#include <partout/models/ConnectionStatus.h>
#include <partout/models/DataCount.h>
#include <partout/tunnel/TunnelEnvironment.h>

namespace {
void EnsureMultithreadedApartment() {
    // Keep an implicit MTA available to the daemon actor and Go callbacks.
    // Activation factories can outlive an individual session.
    static const auto apartment = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        winrt::check_hresult(CoIncrementMTAUsage(&cookie));
        return cookie;
    }();
    (void)apartment;
}

template<typename T>
void WriteValue(const Partout::PersistentStore &store, const char *key, const T &value) noexcept {
    try {
        store.SetEnvironmentValue(key, Partout::Json(value).Encode().c_str());
    } catch (...) {
        Partout::Log::AppendError("Partout: unable to encode tunnel state");
    }
}
}

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {
struct VpnChannelRuntime::Impl final {
    enum class StartupStatus {
        waiting,
        connecting,
        connected,
        running,
        failed
    };

    VpnChannel vpn_channel;
    std::string profile;
    std::string cache_dir;
    partout_daemon_options c_daemon_options;
    Models::TunnelControllerOptions controller_options;
    ErrorLocalizer localize_error;
    std::string environment_prefix;
    std::atomic_bool canceled{false};
    bool daemon_started = false;

    std::optional<NetworkMonitor> monitor;
    std::optional<PersistentStore> store;

    // Packet callbacks borrow the channel only while holding this gate.
    // Stop waits for those borrows before destroying native state.
    std::mutex channel_mutex;
    std::unique_ptr<Channel> channel;
    std::mutex startup_mutex;
    std::condition_variable startup_changed;
    std::string startup_error;
    StartupStatus startup_status = StartupStatus::waiting;

    Impl(
        VpnChannel const &value,
        const std::string &profile_json,
        const Runtime::DaemonOptions &daemon_options,
        std::string prefix,
        Models::TunnelControllerOptions controller_options_value,
        ErrorLocalizer localizer
    );
    ~Impl();

    void Start();
    void Stop() noexcept;
    partout_daemon_bindings Bindings() noexcept;
    void SetDelegate(const partout_controller_delegate *delegate);
    void OnCancel(const char *code) noexcept;
    void ReportError(const Models::PartoutErrorPair &pair) noexcept;
    void WaitForConnection();
    void OnConnectionStatus(const Models::ConnectionStatus &status) noexcept;
    void CheckChannel(VpnChannel const &value) const;
    bool StartupCompleteLocked() const;
};

VpnChannelRuntime::VpnChannelRuntime(
    VpnChannel const &channel,
    const std::string &profile,
    const Runtime::DaemonOptions &daemon_options,
    std::string environment_prefix,
    Models::TunnelControllerOptions controller_options,
    ErrorLocalizer localize_error
) try
    : impl_(std::make_unique<Impl>(
        channel, profile, daemon_options, std::move(environment_prefix),
        std::move(controller_options), std::move(localize_error)
    )) {} catch (...) {
    throw WinRT::FromCurrentException();
}

VpnChannelRuntime::~VpnChannelRuntime() = default;

void VpnChannelRuntime::Connect(VpnChannel const &channel) try {
    impl_->CheckChannel(channel);
    impl_->Start();
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Disconnect(VpnChannel const &channel) try {
    impl_->CheckChannel(channel);
    Log::AppendDebug("Partout::VpnChannelRuntime: disconnect requested");
    impl_->Stop();
    Log::AppendInfo("Partout::VpnChannelRuntime: disconnected");
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Encapsulate(
    VpnChannel const &channel,
    VpnPacketBufferList const &packets,
    VpnPacketBufferList const &encapsulated_packets
) try {
    impl_->CheckChannel(channel);
    (void)encapsulated_packets;
    std::lock_guard lock(impl_->channel_mutex);
    if (impl_->channel) impl_->channel->Encapsulate(packets);
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Decapsulate(
    VpnChannel const &channel,
    VpnPacketBuffer const &packet,
    VpnPacketBufferList const &decapsulated_packets,
    VpnPacketBufferList const &control_packets
) try {
    impl_->CheckChannel(channel);
    if (Channel::IsMarker(packet)) {
        Log::AppendDebug("Partout::VpnChannelRuntime: marker decapsulated: tick=%llu", GetTickCount64());
    } else {
        Log::AppendError("Partout::VpnChannelRuntime: unexpected packet in Decapsulate");
    }
    (void)decapsulated_packets;
    (void)control_packets;
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::GetKeepAlivePayload(VpnChannel const &channel,
                                            VpnPacketBuffer &keep_alive_packet) try {
    impl_->CheckChannel(channel);
    keep_alive_packet = nullptr;
    Log::AppendDebug("Partout::VpnChannelRuntime: keepalive requested: payload=none");
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Cancel() noexcept {
    impl_->canceled.store(true);
    std::scoped_lock lock(impl_->startup_mutex);
    impl_->startup_status = Impl::StartupStatus::failed;
    impl_->startup_changed.notify_all();
}

// Runtime implementation.

VpnChannelRuntime::Impl::Impl(
    VpnChannel const &value,
    const std::string &profile_json,
    const Runtime::DaemonOptions &daemon_options,
    std::string prefix,
    Models::TunnelControllerOptions controller_options_value,
    ErrorLocalizer localizer
)
    : vpn_channel(value), profile(profile_json),
      cache_dir(daemon_options.cache_dir.value_or(std::string())),
      c_daemon_options{}, controller_options(std::move(controller_options_value)),
      localize_error(std::move(localizer)), environment_prefix(std::move(prefix)) {
    if (!vpn_channel || profile.empty() || environment_prefix.empty()) {
        throw hresult_invalid_argument();
    }
    c_daemon_options.starts_immediately = daemon_options.starts_immediately;
    c_daemon_options.cancels_unrecoverable = daemon_options.cancels_unrecoverable;
    c_daemon_options.cache_dir = daemon_options.cache_dir ? cache_dir.c_str() : nullptr;
    c_daemon_options.min_data_count_delta = daemon_options.min_data_count_delta;
    switch (daemon_options.crypto) {
        case Runtime::CryptoBackend::Default: c_daemon_options.crypto = PartoutCryptoDefault; break;
        case Runtime::CryptoBackend::OpenSSL: c_daemon_options.crypto = PartoutCryptoOpenSSL; break;
        case Runtime::CryptoBackend::MbedTLS: c_daemon_options.crypto = PartoutCryptoMbedTLS; break;
        case Runtime::CryptoBackend::Native: c_daemon_options.crypto = PartoutCryptoNative; break;
        default: throw hresult_invalid_argument();
    }
}

VpnChannelRuntime::Impl::~Impl() {
    Stop();
}

void VpnChannelRuntime::Impl::Start() {
    Stop();
    {
        std::scoped_lock lock(startup_mutex);
        if (canceled.load()) throw hresult_canceled();
        startup_error.clear();
        startup_status = StartupStatus::waiting;
    }
    Log::AppendDebug("Partout::VpnChannelRuntime: connect requested");
    try {
        Models::TaggedProfile decoded;
        try {
            decoded = Models::TaggedProfile::FromJson(Json::Parse(profile));
        } catch (...) {
            throw PartoutError::FromCurrentException({Models::PartoutErrorCode::decoding});
        }
        store.emplace(environment_prefix, decoded.id);
        store->Clear();
        const auto prepared = Profile::PrepareInteractive(
            decoded,
            [this](bool needs_otp) {
                using winrt::Windows::Foundation::AsyncStatus;
                if (canceled.load()) throw hresult_canceled();
                const auto type = needs_otp ? VpnCredentialType::UsernameOtpPin :
                    VpnCredentialType::UsernamePassword;
                const auto operation = vpn_channel.RequestCredentialsAsync(type);
                const auto deadline = std::chrono::steady_clock::now() + VpnChannelRuntime::CredentialPromptTimeout;
                while (operation.Status() == AsyncStatus::Started) {
                    if (canceled.load()) {
                        try {
                            operation.Cancel();
                        } catch (...) {}
                        throw hresult_canceled();
                    }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        try {
                            operation.Cancel();
                        } catch (...) {}
                        throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
                    }
                    std::this_thread::sleep_for(VpnChannelRuntime::AsyncPollInterval);
                }
                if (canceled.load()) throw hresult_canceled();
                const auto result = operation.GetResults();
                if (!result) throw hresult_canceled();
                const auto passkey = result.PasskeyCredential();
                if (!passkey) throw hresult_canceled();
                TunnelCredentials credentials{};
                credentials.username = to_string(passkey.UserName());
                credentials.password = to_string(passkey.Password());
                return credentials;
            }
        );
        if (canceled.load()) throw hresult_canceled();
        // Neither the registration nor the stored profile receives these credentials.
        std::string connection_profile;
        try {
            connection_profile = prepared.ToJson().Encode();
        } catch (...) {
            throw PartoutError::FromCurrentException({Models::PartoutErrorCode::encoding});
        }
        EnsureMultithreadedApartment();
        monitor.emplace();
        {
            std::lock_guard lock(channel_mutex);
            channel = std::make_unique<Channel>(vpn_channel);
        }
        const auto bindings = Bindings();
        partout_daemon_start_args args{};
        args.profile = connection_profile.c_str();
        args.options = c_daemon_options;
        args.bindings = &bindings;
        // The C ABI consumes the bindings even if startup fails.
        if (partout_daemon_start(&args) != PartoutCompletionCodeOK) {
            throw hresult_error(E_FAIL, L"Unable to start Partout daemon");
        }
        daemon_started = true;
        Log::AppendDebug("Partout::VpnChannelRuntime: waiting for connection");
        WaitForConnection();
        Log::AppendInfo("Partout::VpnChannelRuntime: connected");
    } catch (...) {
        const auto failure = to_hresult();
        Log::AppendError("Partout::VpnChannelRuntime: connect failed: HRESULT=0x%08x",
            static_cast<unsigned int>(failure.value)
        );
        Stop();
        try {
            if (const auto pair = PartoutError::ParseCode(startup_error)) {
                ReportError(*pair);
            } else {
                ReportError(WinRT::FromCurrentException().ErrorPair());
            }
        } catch (...) {}
        throw;
    }
}

void VpnChannelRuntime::Impl::Stop() noexcept {
    // Destroying the daemon joins its actor and drains accepted preparation,
    // detaches native receive callbacks, and releases its transports.
    if (daemon_started) {
        // Hold preserves the final environment for the app. Stop releases the runtime.
        partout_daemon_hold();
        partout_daemon_stop();
        daemon_started = false;
    }
    monitor.reset();
    store.reset();
    std::unique_ptr<Channel> closing;
    {
        std::lock_guard lock(channel_mutex);
        closing = std::move(channel);
    }
    // VpnChannel.Stop can reenter the plugin. Never hold the callback gate.
    closing.reset();
    try {
        Partout::Log::Flush();
    } catch (...) {}
}

partout_daemon_bindings VpnChannelRuntime::Impl::Bindings() noexcept {
    // Both callback tables borrow this runtime until daemon destruction.
    partout_daemon_bindings bindings{};
    bindings.controller = this;
    auto &functions = bindings.controller_functions;
    functions.set_delegate = [](void *ctx, const partout_controller_delegate *delegate) {
        static_cast<Impl *>(ctx)->SetDelegate(delegate);
    };
    functions.set_tunnel = [](void *ctx, const char *, const char *json) noexcept -> partout_tun {
        auto &runtime = *static_cast<Impl *>(ctx);
        try {
            const NetworkSettings settings{json, runtime.controller_options};
            return WinRT::WrapTun(runtime.channel->Start(settings));
        } catch (...) {
            Log::AppendError("Partout: channel start failed: HRESULT=0x%08x",
                static_cast<unsigned>(to_hresult().value)
            );
            return nullptr;
        }
    };
    functions.report_snapshot = [](void *ctx, const char *json) noexcept {
        const auto &runtime = *static_cast<Impl *>(ctx);
        if (!json || !runtime.controller_options.logsSnapshots) return;
        try {
            Log::AppendDebug("Partout::VpnChannelRuntime: snapshot: %s", Log::Sensitive(json));
        } catch (...) {}
    };
    functions.set_environment_value = [](void *ctx, const char *key, const char *json) noexcept {
        static_cast<Impl *>(ctx)->store->SetEnvironmentValue(key, json);
    };
    functions.clear_tunnel = [](void *, bool kill_switch) {
        // Retain the routes across reconnects to avoid temporary leaks.
        if (kill_switch) Log::AppendNotice("Partout: kill switch not implemented");
    };
    functions.cancel_tunnel = [](void *ctx, const char *code) noexcept {
        static_cast<Impl *>(ctx)->OnCancel(code);
    };
    functions.configure_sockets = WinRT::ConfigureSockets;
    bindings.events.ctx = this;
    bindings.events.set_connection_status = [](void *ctx, const char *status) noexcept {
        const auto parsed = Models::TryReadStringEnum<Models::ConnectionStatus>(status);
        if (!parsed) return;
        auto &runtime = *static_cast<Impl *>(ctx);
        WriteValue(*runtime.store, TunnelEnvironment::ConnectionStatusKey, *parsed);
        runtime.OnConnectionStatus(*parsed);
    };
    bindings.events.set_data_count = [](void *ctx, uint64_t received, uint64_t sent) noexcept {
        const auto &runtime = *static_cast<Impl *>(ctx);
        constexpr auto Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        if (received > Maximum || sent > Maximum) {
            runtime.store->SetEnvironmentValue(TunnelEnvironment::DataCountKey, nullptr);
            return;
        }
        const Models::DataCount count{static_cast<int64_t>(received), static_cast<int64_t>(sent)};
        WriteValue(*runtime.store, TunnelEnvironment::DataCountKey, count);
    };
    bindings.events.set_last_error_code = [](void *ctx, const char *code) noexcept {
        if (!code) return;
        const auto &runtime = *static_cast<Impl *>(ctx);
        WriteValue(*runtime.store, TunnelEnvironment::LastErrorCodeKey, code);
    };
    bindings.events.remove = [](void *ctx, const char *key) noexcept {
        static_cast<Impl *>(ctx)->store->SetEnvironmentValue(key, nullptr);
    };
    return bindings;
}

void VpnChannelRuntime::Impl::SetDelegate(const partout_controller_delegate *delegate) {
    if (!delegate) {
        monitor->Stop();
        return;
    }
    monitor->Start([callbacks = *delegate](bool reachable, bool changed) {
        Log::AppendInfo("Partout: physical network changed: reachable=%s, refresh=%s",
            reachable ? "true" : "false", changed ? "true" : "false"
        );
        const partout_reachability info{reachable};
        if (callbacks.on_reachability) callbacks.on_reachability(callbacks.ctx, &info);
        if (changed && reachable && callbacks.on_better_path) callbacks.on_better_path(callbacks.ctx);
    });
}

void VpnChannelRuntime::Impl::OnCancel(const char *code) noexcept {
    {
        std::scoped_lock lock(startup_mutex);
        if (startup_status != StartupStatus::running) {
            try {
                startup_error = code ? code : "operationCancelled";
            } catch (...) {}
            startup_status = StartupStatus::failed;
            startup_changed.notify_all();
            return;
        }
    }
    if (code && localize_error) {
        try {
            if (const auto pair = PartoutError::ParseCode(code)) ReportError(*pair);
        } catch (...) {}
    }
    channel->StopAsync();
}

void VpnChannelRuntime::Impl::ReportError(const Models::PartoutErrorPair &pair) noexcept {
    if (!localize_error || canceled.load()) return;
    if (pair.code.value == Models::PartoutErrorCode::operationCancelled) return;
    try {
        const auto message = localize_error(pair);
        if (!message.empty()) vpn_channel.SetErrorMessage(to_hstring(message));
    } catch (...) {
        Log::AppendError("Partout::VpnChannelRuntime: unable to present VPN error");
    }
}

void VpnChannelRuntime::Impl::WaitForConnection() {
    std::unique_lock lock(startup_mutex);
    const bool completed = startup_changed.wait_for(lock, VpnChannelRuntime::StartupTimeout, [this] {
        return StartupCompleteLocked();
    });
    if (canceled.load()) throw hresult_canceled();
    if (!completed) {
        throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT), L"Partout connection timed out");
    }
    if (startup_status == StartupStatus::failed) {
        if (const auto pair = PartoutError::ParseCode(startup_error)) throw PartoutError::FromPair(*pair);
        throw PartoutError({Models::PartoutErrorCode::linkNotActive});
    }
    startup_status = StartupStatus::running;
}

// Called by the daemon, including during partout_daemon_start(). Only
// publish state here: stopping the daemon from its callback would deadlock.
void VpnChannelRuntime::Impl::OnConnectionStatus(const Models::ConnectionStatus &status) noexcept {
    using Status = Models::ConnectionStatus;
    std::scoped_lock lock(startup_mutex);
    if (StartupCompleteLocked()) return;
    switch (status.value) {
    case Status::connecting:
        startup_status = StartupStatus::connecting;
        break;
    case Status::connected:
        startup_status = StartupStatus::connected;
        break;
    case Status::disconnected:
        if (startup_status == StartupStatus::connecting) startup_status = StartupStatus::failed;
        break;
    default:
        break;
    }
    // The daemon emits an initial disconnected status before connecting.
    startup_changed.notify_all();
}

void VpnChannelRuntime::Impl::CheckChannel(VpnChannel const &value) const {
    if (!value || value != vpn_channel) throw hresult_invalid_argument();
}

bool VpnChannelRuntime::Impl::StartupCompleteLocked() const {
    return startup_status == StartupStatus::running ||
           startup_status == StartupStatus::connected ||
           startup_status == StartupStatus::failed;
}

} // namespace Partout
