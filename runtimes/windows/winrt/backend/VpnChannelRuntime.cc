// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "../../SocketPolicy.h"
#include <windows.h>
#include <partout/winrt/VpnChannelRuntime.h>
#include <partout.h>
#include <partout/shared/Json.h>
#include <partout/shared/Log.h>
#include <partout/shared/ProfileExtensions.h>
#include <partout/models/ConnectionStatus.h>
#include <partout/models/DataCount.h>
#include <partout/shared/TunnelEnvironment.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.h>
#include <limits>
#include <mutex>
#include <system_error>
#include <utility>
#include "Channel.h"
#include "../shared/Coder.h"
#include "../shared/Errors.h"
#include "NetworkSettings.h"
#include "../shared/Platform.h"
#include "NetworkMonitor.h"
#include "Tun.h"
#include "SessionRegistry.h"

namespace Partout::WinRT {
namespace {
partout_crypto CryptoBackend(Runtime::CryptoBackend backend) {
    using Backend = Runtime::CryptoBackend;
    switch (backend) {
    case Backend::Default: return PartoutCryptoDefault;
    case Backend::Native: return PartoutCryptoNative;
    case Backend::OpenSSL: return PartoutCryptoOpenSSL;
    case Backend::MbedTLS: return PartoutCryptoMbedTLS;
    }
    throw winrt::hresult_invalid_argument();
}

template<typename T>
void WriteValue(const PersistentStore &store, const char *key, const T &value) noexcept {
    try {
        store.SetEnvironmentValue(key, Json(value).Encode().c_str());
    } catch (...) {
        Log::AppendError("Partout: unable to encode tunnel state");
    }
}
} // namespace

using namespace winrt;
using namespace winrt::Windows::Networking::Vpn;

struct VpnChannelRuntime::Impl final {
    const SessionConfig config;
    SessionRegistry sessions;

    explicit Impl(SessionConfig options) : config(std::move(options)) {
        if (config.environment_prefix.empty() || !config.load_profile) throw hresult_invalid_argument();
    }
};

VpnChannelRuntime::VpnChannelRuntime(
    Runtime::DaemonOptions daemon_options,
    std::string environment_prefix,
    ControllerOptionsLoader load_controller_options,
    ProfileLoader load_profile,
    ErrorLocalizer localize_error
) try : impl_(std::make_unique<Impl>(SessionConfig{
    std::move(daemon_options), std::move(environment_prefix), std::move(load_controller_options),
    std::move(load_profile), std::move(localize_error)
})) {} catch (...) {
    throw FromCurrentException();
}

VpnChannelRuntime::~VpnChannelRuntime() = default;

void VpnChannelRuntime::Connect(VpnChannel const &channel) try {
    if (!channel) throw hresult_invalid_argument();
    const auto id = channel.Id();
    auto &sessions = impl_->sessions;
    const auto session = std::make_shared<Session>(sessions, impl_->config, id, channel);
    if (!sessions.Insert(session)) throw hresult_illegal_method_call();
    try {
        const auto profile = Coder::DecodeId(channel.Configuration().CustomField());
        if (!profile) throw hresult_invalid_argument();
        if (!sessions.ClaimProfile(session, *profile)) throw hresult_illegal_method_call();
        Log::AppendInfo("VpnChannelRuntime::Connect accepted channelId=%u session=%p", id, session.get());
        session->Connect(*profile);
    } catch (...) {
        sessions.Remove(session);
        throw;
    }
} catch (...) {
    throw FromCurrentException();
}

void VpnChannelRuntime::Disconnect(VpnChannel const &channel) noexcept {
    if (!channel) return;
    try {
        const auto id = channel.Id();
        const auto session = impl_->sessions.Disconnect(id);
        Log::AppendInfo(
            "VpnChannelRuntime::Disconnect %s channelId=%u session=%p",
            session ? "matched" : "ignored", id, session.get()
        );
    } catch (...) {
        Log::AppendError("VpnChannelRuntime: unable to identify disconnecting channel");
    }
}

void VpnChannelRuntime::Encapsulate(VpnChannel const &channel, VpnPacketBufferList const &packets) try {
    if (!channel) return;
    if (auto session = impl_->sessions.Find(channel.Id())) session->Encapsulate(packets);
} catch (...) {
    throw FromCurrentException();
}

void VpnChannelRuntime::Decapsulate(VpnChannel const &channel, VpnPacketBuffer const &packet) try {
    if (!channel || !impl_->sessions.Find(channel.Id())) return;
    if (!Channel::IsMarker(packet)) {
        Log::AppendError("Partout: unexpected packet in Decapsulate");
        return;
    }
    Log::AppendDebug("Partout: marker decapsulated at tick %llu", GetTickCount64());
} catch (...) {
    throw FromCurrentException();
}

void Session::Connect(const std::string &profile_id) {
    CheckStarting();
    try {
        StartDaemon(profile_id);
        WaitForStartup(VpnChannelRuntime::StartupTimeout);
    } catch (...) {
        const auto error = AbortStartup(std::current_exception());
        Report(error.ErrorPair());
        throw error;
    }
}

void Session::Encapsulate(VpnPacketBufferList const &packets) {
    std::lock_guard lock(packet_mutex_);
    if (channel_) channel_->Encapsulate(packets);
}

void Session::Finish() noexcept {
    // Drain callbacks and release the TUN before destroying its channel.
    if (daemon_) {
        partout_daemon_hold(&daemon_);
        partout_daemon_stop(&daemon_);
    }
    monitor_.reset();
    store_.reset();
    std::unique_ptr<Channel> closing;
    {
        std::lock_guard lock(packet_mutex_);
        closing = std::move(channel_);
    }
    // VpnChannel.Stop can reenter the plugin.
    closing.reset();
}

TunnelCredentials Session::Credentials(bool needs_otp) {
    using winrt::Windows::Foundation::AsyncStatus;
    CheckStarting();
    const auto type = needs_otp ? VpnCredentialType::UsernameOtpPin : VpnCredentialType::UsernamePassword;
    const auto prompt = vpn_.RequestCredentialsAsync(type);
    const auto deadline = std::chrono::steady_clock::now() + VpnChannelRuntime::CredentialPromptTimeout;
    while (prompt.Status() == AsyncStatus::Started) {
        const bool interrupted = WaitForClose(VpnChannelRuntime::AsyncPollInterval);
        if (!interrupted && std::chrono::steady_clock::now() < deadline) continue;
        try {
            prompt.Cancel();
        } catch (...) {}
        if (interrupted) throw hresult_canceled();
        throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    }
    CheckStarting();
    const auto result = prompt.GetResults();
    if (!result) throw hresult_canceled();
    const auto credential = result.PasskeyCredential();
    if (!credential) throw hresult_canceled();
    return {to_string(credential.UserName()), to_string(credential.Password())};
}

void Session::StartDaemon(const std::string &profile_id) {
    if (config_.load_controller_options) controller_options_ = config_.load_controller_options();
    CheckStarting();
    const auto profile = config_.load_profile(profile_id);
    if (profile.id != profile_id) throw hresult_invalid_argument();
    CheckStarting();
    store_.emplace(config_.environment_prefix, profile.id);
    store_->Clear();
    if (!Profile::HasActiveConnection(profile)) throw PartoutError({Models::PartoutErrorCode::noActiveModules});
    const auto prepared = Profile::PrepareInteractive(profile, [this](bool otp) {
        return Credentials(otp);
    });
    std::string json;
    try {
        json = prepared.ToJson().Encode();
    } catch (...) {
        throw PartoutError::FromCurrentException({Models::PartoutErrorCode::encoding});
    }
    EnsureMultithreadedApartment();
    monitor_.emplace();
    {
        std::lock_guard lock(packet_mutex_);
        channel_ = std::make_unique<Channel>(vpn_);
    }
    const auto bindings = Bindings();
    partout_daemon_start_args args{};
    args.profile = json.c_str();
    args.options.starts_immediately = config_.daemon_options.starts_immediately;
    args.options.cancels_unrecoverable = config_.daemon_options.cancels_unrecoverable;
    args.options.cache_dir = config_.daemon_options.cache_dir ? config_.daemon_options.cache_dir->c_str() : nullptr;
    args.options.min_data_count_delta = config_.daemon_options.min_data_count_delta;
    args.options.crypto = CryptoBackend(config_.daemon_options.crypto);
    args.bindings = &bindings;
    CheckStarting();
    // Callbacks may run synchronously before start publishes the handle.
    if (partout_daemon_start(&daemon_, &args) != PartoutCompletionCodeOK) {
        throw hresult_error(E_FAIL, L"Unable to start Partout daemon");
    }
}

void Session::Report(const Models::PartoutErrorPair &error) noexcept {
    if (!config_.localize || error.code.value == Models::PartoutErrorCode::operationCancelled) return;
    try {
        const auto text = config_.localize(error);
        if (!text.empty()) vpn_.SetErrorMessage(to_hstring(text));
    } catch (...) {
        Log::AppendError("Partout: unable to present VPN error");
    }
}

void Session::SetDelegate(const partout_controller_delegate *delegate) {
    if (!delegate) {
        monitor_->Stop();
        return;
    }
    monitor_->Start([callbacks = *delegate](bool reachable, bool path_changed) {
        const partout_reachability info{reachable};
        if (callbacks.on_reachability) callbacks.on_reachability(callbacks.ctx, &info);
        if (reachable && path_changed && callbacks.on_better_path) callbacks.on_better_path(callbacks.ctx);
    });
}

bool Session::ConfigureSockets(
    void *,
    const partout_reachability *,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept {
    try {
        if (!count) return true;
        if (!sockets) return false;
        uint32_t ipv4, ipv6;
        if (!NetworkMonitor::PhysicalInterfaces(nullptr, &ipv4, &ipv6)) return false;
        return Winsock::ConfigureSockets(sockets, count, ipv4, ipv6);
    } catch (const std::system_error &error) {
        Log::AppendError("Partout: socket configuration failed: Winsock=%d", error.code().value());
        return false;
    } catch (...) {
        Log::AppendError("Partout: socket configuration failed: HRESULT=0x%08x",
            static_cast<unsigned>(winrt::to_hresult().value)
        );
        return false;
    }
}

partout_daemon_bindings Session::Bindings() noexcept {
    partout_daemon_bindings bindings{};
    bindings.controller = this;
    auto &functions = bindings.controller_functions;
    functions.configure_sockets = ConfigureSockets;
    functions.set_delegate = [](void *ctx, const partout_controller_delegate *delegate) noexcept {
        try {
            static_cast<Session *>(ctx)->SetDelegate(delegate);
        } catch (...) {
            Log::AppendError("Partout: unable to change network monitoring");
        }
    };
    functions.set_tunnel = [](void *ctx, const char *, const char *json) noexcept -> partout_tun {
        auto &self = *static_cast<Session *>(ctx);
        try {
            self.channel_->Start(NetworkSettings{json, self.controller_options_});
            return WrapTun(self.channel_->MakeTun());
        } catch (...) {
            Log::AppendError("Partout: tunnel setup failed: HRESULT=0x%08x",
                static_cast<unsigned>(to_hresult().value)
            );
            return nullptr;
        }
    };
    functions.clear_tunnel = [](void *, bool kill_switch) noexcept {
        // Keep the channel configured across graceful protocol restarts.
        if (kill_switch) Log::AppendNotice("Partout: kill switch not implemented");
    };
    functions.cancel_tunnel = [](void *ctx, const char *code) noexcept {
        auto &self = *static_cast<Session *>(ctx);
        if (!self.OnCancel(code)) return;
        try {
            if (code) {
                if (const auto error = PartoutError::ParseCode(code)) self.Report(*error);
            }
        } catch (...) {}
        self.registry_.Cancel(self);
    };
    functions.report_snapshot = [](void *ctx, const char *json) noexcept {
        if (!json || !static_cast<Session *>(ctx)->controller_options_.logsSnapshots) return;
        try {
            Log::AppendDebug("Partout: snapshot: %s", Log::Sensitive(json));
        } catch (...) {}
    };
    functions.set_environment_value = [](void *ctx, const char *key, const char *json) noexcept {
        static_cast<Session *>(ctx)->store_->SetEnvironmentValue(key, json);
    };

    auto &events = bindings.events;
    events.ctx = this;
    events.set_connection_status = [](void *ctx, const char *value) noexcept {
        const auto status = Models::TryReadStringEnum<Models::ConnectionStatus>(value);
        if (!status) return;
        auto &self = *static_cast<Session *>(ctx);
        WriteValue(*self.store_, TunnelEnvironment::ConnectionStatusKey, *status);
        self.OnStatus(*status);
    };
    events.set_data_count = [](void *ctx, uint64_t received, uint64_t sent) noexcept {
        auto &store = *static_cast<Session *>(ctx)->store_;
        constexpr auto Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        if (received > Maximum || sent > Maximum) {
            store.SetEnvironmentValue(TunnelEnvironment::DataCountKey, nullptr);
            return;
        }
        const Models::DataCount count{static_cast<int64_t>(received), static_cast<int64_t>(sent)};
        WriteValue(store, TunnelEnvironment::DataCountKey, count);
    };
    events.set_last_error_code = [](void *ctx, const char *code) noexcept {
        if (!code) return;
        auto &self = *static_cast<Session *>(ctx);
        self.OnLastError(code);
        WriteValue(*self.store_, TunnelEnvironment::LastErrorCodeKey, code);
    };
    events.remove = [](void *ctx, const char *key) noexcept {
        static_cast<Session *>(ctx)->store_->SetEnvironmentValue(key, nullptr);
    };
    return bindings;
}
} // namespace Partout::WinRT
