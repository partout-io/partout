// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <partout/Log.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.Threading.h>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace Partout {
// Experimental peer of the VPN framework's connected UDP socket. Only a
// marker crosses loopback. The independent LINK sockets carry all VPN data.
class LoopbackSignal final {
public:
    explicit LoopbackSignal(char marker) : marker_(marker) {}

    ~LoopbackSignal() {
        Stop();
        try {
            socket_.Close();
        } catch (...) {}
    }

    LoopbackSignal(const LoopbackSignal &) = delete;
    LoopbackSignal &operator=(const LoopbackSignal &) = delete;

    static void Connect(
        const std::shared_ptr<LoopbackSignal> &signal,
        winrt::Windows::Networking::Sockets::DatagramSocket const &transport,
        std::chrono::milliseconds timeout
    ) {
        const winrt::Windows::Networking::HostName address{Loopback};
        const auto &socket = signal->socket_;
        socket.MessageReceived([weak = std::weak_ptr<LoopbackSignal>{signal}](auto const &, auto const &args) {
            if (const auto peer = weak.lock()) peer->Echo(args);
        });
        const auto wait = [timeout](const auto &operation) {
            if (operation.wait_for(timeout) == winrt::Windows::Foundation::AsyncStatus::Started) {
                operation.Cancel();
                throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            }
            return operation.GetResults();
        };
        wait(socket.BindEndpointAsync(address, L""));
        wait(transport.ConnectAsync(address, socket.Information().LocalPort()));
        signal->port_ = transport.Information().LocalPort();
        if (signal->port_.empty()) throw winrt::hresult_invalid_argument();
        signal->output_ = wait(socket.GetOutputStreamAsync(address, signal->port_));
    }

    // Keep callbacks independent of both packet paths and the controller lifetime.
    static void Start(
        const std::shared_ptr<LoopbackSignal> &signal,
        std::function<void(char)> transmit,
        std::chrono::milliseconds interval
    ) {
        std::lock_guard lock(signal->mutex_);
        if (signal->timer_) return;
        signal->timer_ = Timer::CreatePeriodicTimer(
            [weak = std::weak_ptr<LoopbackSignal>{signal}, transmit = std::move(transmit)](const Timer &source) {
                if (const auto peer = weak.lock()) peer->Send(source, transmit);
            },
            interval
        );
    }

    void Stop() noexcept {
        Timer timer{nullptr};
        {
            std::lock_guard lock(mutex_);
            std::swap(timer_, timer);
        }
        try {
            if (timer) timer.Cancel();
        } catch (...) {
            Log::AppendError("Partout::LoopbackSignal: timer cancellation failed: HRESULT=0x%08x",
                static_cast<unsigned int>(winrt::to_hresult().value)
            );
        }
    }

private:
    static constexpr auto Loopback = L"127.0.0.1";
    using Timer = winrt::Windows::System::Threading::ThreadPoolTimer;

    void Send(const Timer &source, const std::function<void(char)> &transmit) {
        // A slow framework call must not overlap another send or block Stop.
        std::unique_lock sending(send_mutex_, std::try_to_lock);
        if (!sending) return;
        {
            std::lock_guard lock(mutex_);
            if (timer_ != source) return;
        }
        try {
            transmit(marker_);
        } catch (...) {
            Log::AppendError("Partout::LoopbackSignal: marker send failed: HRESULT=0x%08x",
                static_cast<unsigned int>(winrt::to_hresult().value)
            );
            return;
        }
        Log::AppendDebug("Partout::LoopbackSignal: marker flushed: tick=%llu", GetTickCount64());
    }

    void Echo(winrt::Windows::Networking::Sockets::DatagramSocketMessageReceivedEventArgs const &args) try {
        std::lock_guard lock(mutex_);
        if (!timer_ || args.RemotePort() != port_ || args.RemoteAddress().CanonicalName() != Loopback) return;
        const auto reader = args.GetDataReader();
        if (reader.UnconsumedBufferLength() != 1) return;
        const auto buffer = reader.ReadBuffer(1);
        if (static_cast<char>(buffer.data()[0]) != marker_) return;
        output_.WriteAsync(buffer).Completed([](auto const &operation, auto) {
            try {
                if (operation.GetResults() != 1) {
                    Log::AppendError("Partout::LoopbackSignal: incomplete marker echo");
                    return;
                }
                Log::AppendDebug("Partout::LoopbackSignal: marker echoed: tick=%llu", GetTickCount64());
            } catch (...) {
                Log::AppendError("Partout::LoopbackSignal: marker echo failed: HRESULT=0x%08x",
                    static_cast<unsigned int>(winrt::to_hresult().value)
                );
            }
        });
    } catch (...) {
        Log::AppendError("Partout::LoopbackSignal: marker receive failed: HRESULT=0x%08x",
            static_cast<unsigned int>(winrt::to_hresult().value)
        );
    }

    const char marker_;
    winrt::Windows::Networking::Sockets::DatagramSocket socket_;
    winrt::Windows::Storage::Streams::IOutputStream output_{nullptr};
    winrt::hstring port_;
    std::mutex mutex_;
    std::mutex send_mutex_;
    Timer timer_{nullptr};
};
} // namespace Partout
