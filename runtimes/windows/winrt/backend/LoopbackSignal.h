// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.Threading.h>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>

namespace Partout::WinRT {
// Experimental peer of the VPN framework's connected UDP socket. Only a
// marker crosses loopback. The independent LINK sockets carry all VPN data.
class LoopbackSignal final {
public:
    explicit LoopbackSignal(char marker);
    ~LoopbackSignal();
    LoopbackSignal(const LoopbackSignal &) = delete;
    LoopbackSignal &operator=(const LoopbackSignal &) = delete;

    static void Connect(
        const std::shared_ptr<LoopbackSignal> &signal,
        winrt::Windows::Networking::Sockets::DatagramSocket const &transport,
        std::chrono::milliseconds timeout
    );

    // Keep callbacks independent of both packet paths and the channel lifetime.
    static void Start(
        const std::shared_ptr<LoopbackSignal> &signal,
        std::function<void(char)> transmit,
        std::chrono::milliseconds interval
    );
    void Stop() noexcept;

private:
    using Timer = winrt::Windows::System::Threading::ThreadPoolTimer;

    void Send(const Timer &source, const std::function<void(char)> &transmit);
    void Echo(winrt::Windows::Networking::Sockets::DatagramSocketMessageReceivedEventArgs const &args);

    const char marker_;
    winrt::Windows::Networking::Sockets::DatagramSocket socket_;
    winrt::Windows::Storage::Streams::IOutputStream output_{nullptr};
    winrt::hstring port_;
    std::mutex mutex_;
    std::mutex send_mutex_;
    Timer timer_{nullptr};
};
} // namespace Partout::WinRT
