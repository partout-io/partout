// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <winsock2.h>
#include <partout/Log.h>
#include <winrt/Windows.Foundation.h>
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
    explicit LoopbackSignal(char marker) : marker_(marker) {
        WSADATA data{};
        const auto error = WSAStartup(MAKEWORD(2, 2), &data);
        if (error) throw winrt::hresult_error(HRESULT_FROM_WIN32(error));
    }

    ~LoopbackSignal() {
        Stop();
        if (socket_ != INVALID_SOCKET) closesocket(socket_);
        WSACleanup();
    }

    LoopbackSignal(const LoopbackSignal &) = delete;
    LoopbackSignal &operator=(const LoopbackSignal &) = delete;

    uint16_t Bind() {
        socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket_ == INVALID_SOCKET) ThrowSocketError();
        u_long nonblocking = 1;
        if (ioctlsocket(socket_, FIONBIO, &nonblocking)) ThrowSocketError();
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(socket_, reinterpret_cast<sockaddr *>(&local), sizeof(local))) ThrowSocketError();
        int size = sizeof(local);
        if (getsockname(socket_, reinterpret_cast<sockaddr *>(&local), &size)) ThrowSocketError();
        return ntohs(local.sin_port);
    }

    void Connect(uint16_t port) {
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = htons(port);
        if (connect(socket_, reinterpret_cast<sockaddr *>(&peer), sizeof(peer))) ThrowSocketError();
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
                if (const auto peer = weak.lock()) peer->Exchange(source, transmit);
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
    using Timer = winrt::Windows::System::Threading::ThreadPoolTimer;

    void Exchange(const Timer &source, const std::function<void(char)> &transmit) {
        // A slow framework call must not overlap another exchange or block Stop.
        std::unique_lock exchange(exchange_mutex_, std::try_to_lock);
        if (!exchange) return;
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
        if (!ReceiveMarker()) return;
        std::lock_guard lock(mutex_);
        if (timer_ != source) return;
        if (send(socket_, &marker_, 1, 0) != 1) {
            Log::AppendError("Partout::LoopbackSignal: marker echo failed: Winsock=%d", WSAGetLastError());
            return;
        }
        Log::AppendDebug("Partout::LoopbackSignal: marker echoed: tick=%llu", GetTickCount64());
    }

    bool ReceiveMarker() const {
        // The channel flush can complete before the UDP datagram arrives.
        WSAPOLLFD poll{socket_, POLLRDNORM, 0};
        const auto ready = WSAPoll(&poll, 1, 250);
        if (ready == SOCKET_ERROR) {
            Log::AppendError("Partout::LoopbackSignal: poll failed: Winsock=%d", WSAGetLastError());
            return false;
        }
        if (!ready) {
            Log::AppendError("Partout::LoopbackSignal: marker receive timed out");
            return false;
        }
        char marker[2]{};
        const auto size = recv(socket_, marker, sizeof(marker), 0);
        if (size == SOCKET_ERROR) {
            Log::AppendError("Partout::LoopbackSignal: marker receive failed: Winsock=%d", WSAGetLastError());
            return false;
        }
        if (size != 1 || marker[0] != marker_) {
            Log::AppendError("Partout::LoopbackSignal: unexpected datagram: bytes=%d", size);
            return false;
        }
        return true;
    }

    [[noreturn]] static void ThrowSocketError() {
        const auto error = WSAGetLastError();
        throw winrt::hresult_error(HRESULT_FROM_WIN32(error));
    }

    const char marker_;
    SOCKET socket_ = INVALID_SOCKET;
    std::mutex mutex_;
    std::mutex exchange_mutex_;
    Timer timer_{nullptr};
};
} // namespace Partout
