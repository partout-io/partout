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
#include <string>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.h>
#include <winrt/Windows.Storage.Streams.h>
#include <partout/extensions/ProfileExtensions.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <partout.h>
#include <partout/Json.h>
#include <partout/Log.h>
#include "backend/Errors.h"
#include "backend/PersistentStore.h"
#include "backend/Platform.h"
#include "backend/TunnelController.h"
#include <partout/models/ConnectionStatus.h>
#include <partout/models/DataCount.h>
#include <partout/tunnel/TunnelEnvironment.h>

namespace {
template<typename T>
void WriteValue(const Partout::PersistentStore &store, const char *key, const T &value) noexcept {
    try {
        store.SetEnvironmentValue(key, Partout::Json(value).Encode().c_str());
    } catch (...) {
        Partout::Log::AppendError("Partout: unable to encode tunnel state");
    }
}
}

namespace {

// Independent Winsock reads do not activate the VPN background task. Keep one
// activation alive until the session drains its sockets or Windows cancels it.
struct SessionDeferral final {
    const ULONGLONG started = GetTickCount64();
    winrt::Windows::ApplicationModel::Background::BackgroundTaskDeferral deferral;
    std::atomic_bool completed{false};

    explicit SessionDeferral(
        winrt::Windows::ApplicationModel::Background::IBackgroundTaskInstance const &task
    ) : deferral(task.GetDeferral()) {}

    ~SessionDeferral() {
        Complete();
    }

    void Complete() noexcept {
        if (completed.exchange(true)) return;
        try {
            deferral.Complete();
        } catch (...) {
            Partout::Log::AppendError("VPN background task completion failed");
        }
    }
};

} // namespace

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout {
struct VpnChannelRuntime::Impl {
    enum class StartupStatus {
        waiting,
        connecting,
        connected,
        running,
        failed
    };

    VpnChannel channel;
    std::string profile;
    std::string cache_dir;
    partout_daemon_options c_daemon_options;
    Models::TunnelControllerOptions controller_options;
    ErrorLocalizer localize_error;
    std::string environment_prefix;
    std::atomic_bool canceled{false};
    bool daemon_started = false;
    std::shared_ptr<SessionDeferral> background_task;

    // Packet callbacks borrow the controller only while holding this gate.
    // Stop waits for those borrows before destroying native state.
    std::mutex controller_mutex;
    std::unique_ptr<TunnelController> controller;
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
    bool OnCancel(const char *code) noexcept;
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

void VpnChannelRuntime::RetainBackgroundTask(
    Windows::ApplicationModel::Background::IBackgroundTaskInstance const &task
) noexcept try {
    const auto needs_task = [this] {
        return impl_->controller && (!impl_->background_task || impl_->background_task->completed.load());
    };
    {
        std::lock_guard lock(impl_->controller_mutex);
        if (!needs_task()) return;
    }
    // Neither task registration nor completion may run under the callback gate.
    auto active = std::make_shared<SessionDeferral>(task);
    task.Canceled([weak = std::weak_ptr<SessionDeferral>{active}](auto const &, auto reason) {
        if (const auto pending = weak.lock()) {
            const auto now = GetTickCount64();
            pending->Complete();
            Log::AppendInfo(
                "VPN task canceled: reason=%d tick=%llu age_ms=%llu",
                static_cast<int>(reason), now, now - pending->started
            );
        }
    });
    const auto started = active->started;
    {
        std::lock_guard lock(impl_->controller_mutex);
        if (!needs_task()) return;
        impl_->background_task.swap(active);
    }
    Log::AppendInfo("VPN task retained: tick=%llu", started);
} catch (...) {
    Log::AppendError("VPN background task deferral failed: HRESULT=0x%08x", static_cast<unsigned int>(to_hresult().value));
}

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
    // Drop loopback markers. Independent sockets deliver the actual LINK data.
    const auto buffer = packet.Buffer();
    if (buffer.Length() == 1 && static_cast<char>(buffer.data()[0]) == TunnelController::LoopbackMarker) {
        Log::AppendDebug("Partout::VpnChannelRuntime: loopback marker decapsulated: tick=%llu", GetTickCount64());
    } else {
        Log::AppendError("Partout::VpnChannelRuntime: unexpected loopback packet: bytes=%u", buffer.Length());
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
    : channel(value), profile(profile_json),
      cache_dir(daemon_options.cache_dir.value_or(std::string())),
      c_daemon_options{}, controller_options(std::move(controller_options_value)),
      localize_error(std::move(localizer)), environment_prefix(std::move(prefix)) {
    if (!channel || profile.empty() || environment_prefix.empty()) {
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
        PersistentStore store(environment_prefix, decoded.id);
        store.Clear();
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
        partout_daemon_start_args args{};
        args.profile = connection_profile.c_str();
        args.options = c_daemon_options;
        partout_daemon_bindings bindings{};
        {
            std::lock_guard lock(controller_mutex);
            controller = std::make_unique<TunnelController>(
                channel, std::move(store), controller_options, [this](const char *code) noexcept {
                    return OnCancel(code);
                }
            );
            bindings.controller = controller.get();
            bindings.controller_functions = ControllerFunctions();
        }
        // Impl outlives the daemon; Stop() drains callbacks before destruction.
        bindings.events.ctx = this;
        bindings.events.set_connection_status = [](void *ctx, const char *status) noexcept {
            const auto parsed = Models::TryReadStringEnum<Models::ConnectionStatus>(status);
            if (!parsed) return;
            auto &runtime = *static_cast<Impl *>(ctx);
            WriteValue(runtime.controller->Store(), TunnelEnvironment::ConnectionStatusKey, *parsed);
            runtime.OnConnectionStatus(*parsed);
        };
        bindings.events.set_data_count = [](void *ctx, uint64_t received, uint64_t sent) noexcept {
            const auto &store = static_cast<Impl *>(ctx)->controller->Store();
            constexpr auto Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
            if (received > Maximum || sent > Maximum) {
                store.SetEnvironmentValue(TunnelEnvironment::DataCountKey, nullptr);
                return;
            }
            const Models::DataCount count{static_cast<int64_t>(received), static_cast<int64_t>(sent)};
            WriteValue(store, TunnelEnvironment::DataCountKey, count);
        };
        bindings.events.set_last_error_code = [](void *ctx, const char *code) noexcept {
            if (!code) return;
            const auto &store = static_cast<Impl *>(ctx)->controller->Store();
            WriteValue(store, TunnelEnvironment::LastErrorCodeKey, code);
        };
        bindings.events.remove = [](void *ctx, const char *key) noexcept {
            static_cast<Impl *>(ctx)->controller->Store().SetEnvironmentValue(key, nullptr);
        };
        bindings.release = [](partout_daemon_bindings *owned) noexcept {
            // Runtime owns the controller through daemon destruction.
            owned->controller = nullptr;
        };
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
    std::unique_ptr<TunnelController> closing;
    std::shared_ptr<SessionDeferral> pending;
    {
        std::lock_guard lock(controller_mutex);
        closing = std::move(controller);
        pending = std::move(background_task);
    }
    // VpnChannel.Stop can reenter the plugin. Never hold the callback gate.
    closing.reset();
    try {
        Partout::Log::Flush();
    } catch (...) {}
}

bool VpnChannelRuntime::Impl::OnCancel(const char *code) noexcept {
    {
        std::scoped_lock lock(startup_mutex);
        if (startup_status != StartupStatus::running) {
            try {
                startup_error = code ? code : "operationCancelled";
            } catch (...) {}
            startup_status = StartupStatus::failed;
            startup_changed.notify_all();
            return true;
        }
    }
    if (!code || !localize_error) return false;
    try {
        if (const auto pair = PartoutError::ParseCode(code)) ReportError(*pair);
    } catch (...) {}
    return false;
}

void VpnChannelRuntime::Impl::ReportError(const Models::PartoutErrorPair &pair) noexcept {
    if (!localize_error || canceled.load()) return;
    if (pair.code.value == Models::PartoutErrorCode::operationCancelled) return;
    try {
        const auto message = localize_error(pair);
        if (!message.empty()) channel.SetErrorMessage(to_hstring(message));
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
    if (!value || value != channel) throw hresult_invalid_argument();
}

bool VpnChannelRuntime::Impl::StartupCompleteLocked() const {
    return startup_status == StartupStatus::running ||
           startup_status == StartupStatus::connected ||
           startup_status == StartupStatus::failed;
}

} // namespace Partout
