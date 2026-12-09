// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.h>
#include <partout/extensions/ProfileExtensions.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <partout.h>
#include "backend/Log.h"
#include "backend/Errors.h"
#include "backend/ABI.h"
#include "backend/Platform.h"
#include "backend/TunnelController.h"
#include "backend/RuntimeLoop.h"

#include <partout/models/ConnectionStatus.h>

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {
struct VpnChannelRuntime::Impl {
    enum class StartupStatus {
        waiting,
        connecting,
        connected,
        failed
    };

    VpnChannel channel;
    std::string profile;
    std::string cache_dir;
    partout_log_options log_options;
    partout_daemon_options daemon_options;
    Models::TunnelControllerOptions controller_options;
    std::atomic_bool canceled{false};
    bool daemon_started = false;
    std::unique_ptr<RuntimeLoop> loop;

    // Packet callbacks borrow the controller only while holding this gate.
    // Stop waits for those borrows before destroying native state.
    std::mutex controller_mutex;
    std::unique_ptr<TunnelController> controller;
    std::mutex startup_mutex;
    std::condition_variable startup_changed;
    StartupStatus startup_status = StartupStatus::waiting;

    Impl(VpnChannel const &value, const std::string &profile_json, const Runtime::InitializationOptions &initialization,
         const Runtime::DaemonOptions &daemon_options_value, Models::TunnelControllerOptions controller_options_value
    );
    ~Impl();

    void Start();
    void Stop() noexcept;
    void WaitForConnection();
    void OnConnectionStatus(const Models::ConnectionStatus &status) noexcept;
    void CheckChannel(VpnChannel const &value) const;
    bool StartupCompleteLocked() const;
    void Log(partout_log_level level, std::wstring_view message) const noexcept;
};

VpnChannelRuntime::VpnChannelRuntime(VpnChannel const &channel,
                                     const std::string &profile,
                                     const Runtime::InitializationOptions &log_options,
                                     const Runtime::DaemonOptions &daemon_options,
                                     Models::TunnelControllerOptions controller_options
) try
    : impl_(std::make_unique<Impl>(channel, profile, log_options, daemon_options, std::move(controller_options))) {} catch (...) {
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
    impl_->Log(PartoutLogLevelDebug, L"Partout::VpnChannelRuntime: disconnect requested");
    impl_->Stop();
    impl_->Log(PartoutLogLevelInfo, L"Partout::VpnChannelRuntime: disconnected");
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Encapsulate(VpnChannel const &channel, VpnPacketBufferList const &packets,
                                    VpnPacketBufferList const &encapsulated_packets) try {
    impl_->CheckChannel(channel);
    (void)encapsulated_packets;
    std::lock_guard lock(impl_->controller_mutex);
    if (impl_->controller) impl_->controller->Encapsulate(packets);
} catch (...) {
    throw WinRT::FromCurrentException();
}

void VpnChannelRuntime::Decapsulate(VpnChannel const &channel, VpnPacketBuffer const &packet,
                                    VpnPacketBufferList const &decapsulated_packets,
                                    VpnPacketBufferList const &control_packets) try {
    impl_->CheckChannel(channel);
    (void)decapsulated_packets;
    (void)control_packets;
    std::lock_guard lock(impl_->controller_mutex);
    if (impl_->controller) impl_->controller->Decapsulate(packet);
} catch (...) {
    throw WinRT::FromCurrentException();
}

// FIXME: ###, Windows, Supply the protocol keepalive payload when required.
void VpnChannelRuntime::GetKeepAlivePayload(VpnChannel const &channel,
                                            VpnPacketBuffer &keep_alive_packet) try {
    impl_->CheckChannel(channel);
    keep_alive_packet = nullptr;
    impl_->Log(PartoutLogLevelDebug,
               L"Partout::VpnChannelRuntime: keepalive requested: payload=none");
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
    const Runtime::InitializationOptions &initialization,
    const Runtime::DaemonOptions &daemon_options_value,
    Models::TunnelControllerOptions controller_options_value
)
    : channel(value), profile(profile_json),
      cache_dir(daemon_options_value.cache_dir.value_or(std::string())),
      log_options{}, daemon_options{}, controller_options(std::move(controller_options_value)) {
    if (!channel || profile.empty()) {
        throw hresult_invalid_argument();
    }
    log_options.level = static_cast<int>(initialization.log_level);
    log_options.private_data = initialization.logs_private_data;
    log_options.callback = initialization.logger_fn;
    log_options.ctx = initialization.logger_ctx;
    daemon_options.starts_immediately = daemon_options_value.starts_immediately;
    daemon_options.cancels_unrecoverable = daemon_options_value.cancels_unrecoverable;
    daemon_options.cache_dir = daemon_options_value.cache_dir ? cache_dir.c_str() : nullptr;
    daemon_options.min_data_count_delta = daemon_options_value.min_data_count_delta;
    switch (daemon_options_value.crypto) {
        case Runtime::CryptoBackend::Default: daemon_options.crypto = PartoutCryptoDefault; break;
        case Runtime::CryptoBackend::OpenSSL: daemon_options.crypto = PartoutCryptoOpenSSL; break;
        case Runtime::CryptoBackend::MbedTLS: daemon_options.crypto = PartoutCryptoMbedTLS; break;
        case Runtime::CryptoBackend::Native: daemon_options.crypto = PartoutCryptoNative; break;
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
        startup_status = StartupStatus::waiting;
    }
    Log(PartoutLogLevelDebug, L"Partout::VpnChannelRuntime: connect requested");
    partout_log_init(&log_options);
    Log::SetLogger(&log_options);
    try {
        Models::TaggedProfile decoded;
        try {
            decoded = Models::TaggedProfile::FromJson(Json::Parse(profile));
        } catch (...) {
            throw PartoutError::FromCurrentException({Models::PartoutErrorCode::decoding});
        }
        const auto prepared = Profile::PrepareInteractive(
            decoded,
            [this](bool needs_otp) {
                using winrt::Windows::Foundation::AsyncStatus;
                if (canceled.load()) throw hresult_canceled();
                const auto type = needs_otp ? VpnCredentialType::UsernameOtpPin :
                    VpnCredentialType::UsernamePassword;
                const auto operation = channel.RequestCredentialsAsync(type);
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
        loop = std::make_unique<RuntimeLoop>();
        partout_daemon_start_args args{};
        args.profile = connection_profile.c_str();
        args.options = daemon_options;
        partout_winrt_callbacks callbacks{};
        callbacks.context = loop.get();
        callbacks.connect = [](
            void *context, const char *host, partout_socket_proto proto, uint16_t port,
            const partout_socket_open_options *options
        ) noexcept {
            return ABI::ConnectOnLoop(static_cast<RuntimeLoop *>(context), host, proto, port, options);
        };
        callbacks.submit = [](void *context, void (*execute)(void *), void *task) noexcept {
            return ABI::SubmitLoop(static_cast<RuntimeLoop *>(context), execute, task);
        };
        callbacks.drain = [](void *context) noexcept {
            ABI::DrainLoop(static_cast<RuntimeLoop *>(context));
        };
        partout_daemon_bindings bindings{};
        bindings.winrt = &callbacks;
        {
            std::lock_guard lock(controller_mutex);
            controller = std::make_unique<TunnelController>(*loop, channel, controller_options);
            bindings.controller = controller.get();
            bindings.controller_functions = ControllerFunctions();
        }
        // Impl outlives the daemon; Stop() drains callbacks before destruction.
        bindings.events.ctx = this;
        bindings.events.set_connection_status = [](void *ctx, const char *status) noexcept {
            const auto parsed = Models::TryReadStringEnum<Models::ConnectionStatus>(status);
            if (!parsed) return;
            static_cast<Impl *>(ctx)->OnConnectionStatus(*parsed);
        };
        bindings.release = [](partout_daemon_bindings *owned) noexcept {
            // Runtime owns the controller and loop through daemon destruction.
            owned->controller = nullptr;
        };
        args.bindings = &bindings;
        // The C ABI consumes the bindings even if startup fails.
        if (partout_daemon_start(&args) != PartoutCompletionCodeOK) {
            throw hresult_error(E_FAIL, L"Unable to start Partout daemon");
        }
        daemon_started = true;
        Log(PartoutLogLevelDebug, L"Partout::VpnChannelRuntime: waiting for connection");
        WaitForConnection();
        Log(PartoutLogLevelInfo, L"Partout::VpnChannelRuntime: connected");
    } catch (...) {
        const auto failure = to_hresult();
        wchar_t message[128]{};
        std::swprintf(message, 128,
                      L"Partout::VpnChannelRuntime: connect failed: HRESULT=0x%08x",
                      static_cast<unsigned int>(failure.value));
        Log(PartoutLogLevelError, message);
        Stop();
        try {
            channel.SetErrorMessage(L"Unable to start Partout VPN channel");
        } catch (...) {}
        throw;
    }
}

void VpnChannelRuntime::Impl::Stop() noexcept {
    // Destroying the daemon joins its actor and drains accepted preparation,
    // detaches native receive callbacks, and releases its transports.
    if (daemon_started) {
        partout_daemon_stop();
        daemon_started = false;
    }
    if (loop) {
        std::unique_ptr<TunnelController> closing;
        {
            // Wait for current plugin callbacks and reject later ones.
            std::lock_guard lock(controller_mutex);
            closing = std::move(controller);
        }
        // Do not hold the callback gate while calling VpnChannel.Stop.
        // Destroy after all accepted commands, including transport release:
        // TUN handles and socket writers borrow the controller's TUN state.
        loop->Perform([&closing] {
            closing.reset();
        });
        loop->Drain();
        loop.reset(); // Drains remaining commands, joins, then uninitializes MTA.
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
        throw PartoutError({Models::PartoutErrorCode::linkNotActive});
    }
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
    if (!value || value != channel) throw hresult_invalid_argument();
}

bool VpnChannelRuntime::Impl::StartupCompleteLocked() const {
    return startup_status == StartupStatus::connected ||
           startup_status == StartupStatus::failed;
}

void VpnChannelRuntime::Impl::Log(partout_log_level level, std::wstring_view message) const noexcept {
    try {
        channel.LogDiagnosticMessage(hstring{message});
    } catch (...) {}
    try {
        if (log_options.callback) {
            const auto text = to_string(hstring{message});
            log_options.callback(log_options.ctx, nullptr, level, text.c_str());
        }
    } catch (...) {}
}

} // namespace Partout
