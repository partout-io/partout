// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include "backend/Channel.h"
#include "backend/LoopbackSignal.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#include "backend/Platform.h"
#include "backend/Tun.h"
#include <array>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>

namespace {
void LoopbackMarkers() {
    using namespace std::chrono_literals;
    constexpr char TestMarker = '\xA5';
    auto signal = std::make_shared<Partout::LoopbackSignal>(TestMarker);
    winrt::Windows::Networking::Sockets::DatagramSocket receiver;
    struct Markers final {
        std::mutex mutex;
        std::condition_variable changed;
        unsigned count = 0;
    };
    auto markers = std::make_shared<Markers>();
    receiver.MessageReceived([markers](auto const &, auto const &args) {
        const auto reader = args.GetDataReader();
        assert(reader.UnconsumedBufferLength() == 1 && static_cast<char>(reader.ReadByte()) == TestMarker);
        std::lock_guard lock(markers->mutex);
        ++markers->count;
        markers->changed.notify_one();
    });
    Partout::LoopbackSignal::Connect(signal, receiver, 5s);
    // Stand in for VpnChannel's send path with the connected WinRT socket.
    const auto sendMarker = [](const auto &socket, char marker) {
        winrt::Windows::Storage::Streams::DataWriter writer{socket.OutputStream()};
        writer.WriteByte(marker);
        const auto written = writer.StoreAsync().get();
        assert(written == 1);
        writer.DetachStream();
    };
    const auto expectQuiet = [&](unsigned count) {
        std::unique_lock lock(markers->mutex);
        assert(!markers->changed.wait_for(lock, 300ms, [&] { return markers->count != count; }));
    };

    // A bound peer must filter both the marker and the sender before echoing.
    winrt::Windows::Networking::Sockets::DatagramSocket other;
    other.MessageReceived([](auto const &, auto const &) { assert(false); });
    const auto info = receiver.Information();
    other.ConnectAsync(info.RemoteAddress(), info.RemotePort()).get();
    Partout::LoopbackSignal::Start(signal, [](char) {}, 2s);
    sendMarker(receiver, 'X');
    sendMarker(other, TestMarker);
    expectQuiet(0);
    other.Close();
    signal->Stop();

    Partout::LoopbackSignal::Start(signal, [receiver, sendMarker](char marker) {
        sendMarker(receiver, marker);
    }, 100ms);
    unsigned stopped;
    {
        std::unique_lock lock(markers->mutex);
        assert(markers->changed.wait_for(lock, 2s, [&] { return markers->count >= 2; }));
        stopped = markers->count;
    }
    signal->Stop();
    sendMarker(receiver, TestMarker);
    expectQuiet(stopped);
    receiver.Close();
}

void ReceivePackets() {
    Partout::Channel channel{winrt::Windows::Networking::Vpn::VpnChannel{nullptr}};
    Partout::Tun tun(channel);
    uint8_t bytes[2]{1, 2};
    assert(tun.Read(bytes, sizeof(bytes)) == PartoutIOWouldBlock);
    assert(WaitForSingleObject(tun.Handle(), 0) == WAIT_TIMEOUT);
    tun.Push(bytes, sizeof(bytes));
    tun.Push(bytes + 1, 1);
    bytes[0] = 0;
    assert(tun.Read(bytes, 1) == -1);
    assert(GetLastError() == ERROR_INSUFFICIENT_BUFFER);
    assert(tun.Read(bytes, sizeof(bytes)) == 2);
    assert(bytes[0] == 1 && bytes[1] == 2);
    assert(WaitForSingleObject(tun.Handle(), 0) == WAIT_OBJECT_0);
    assert(tun.Read(bytes, sizeof(bytes)) == 1 && bytes[0] == 2);
    assert(WaitForSingleObject(tun.Handle(), 0) == WAIT_TIMEOUT);
}

void QueueBounds() {
    Partout::Channel channel{winrt::Windows::Networking::Vpn::VpnChannel{nullptr}};
    Partout::Tun tun(channel);
    std::array<uint8_t, 4096> packet{};
    for (unsigned i = 0; i < 129; ++i) {
        packet[0] = static_cast<uint8_t>(i);
        tun.Push(packet.data(), 1);
    }
    for (unsigned i = 0; i < 128; ++i) {
        assert(tun.Read(packet.data(), packet.size()) == 1 && packet[0] == i);
    }
    assert(tun.Read(packet.data(), packet.size()) == PartoutIOWouldBlock);

    // Fill the byte ring from a nonzero offset so the final packet wraps.
    for (unsigned i = 0; i < 65; ++i) {
        packet.fill(static_cast<uint8_t>(i));
        tun.Push(packet.data(), packet.size());
    }
    for (unsigned i = 0; i < 64; ++i) {
        assert(tun.Read(packet.data(), packet.size()) == 4096);
        assert(packet.front() == i && packet.back() == i);
    }
    assert(WaitForSingleObject(tun.Handle(), 0) == WAIT_TIMEOUT);
}

void SocketPolicy() {
    const auto configure = Partout::WinRT::ConfigureSockets;
    assert(configure(nullptr, nullptr, nullptr, 0));
    assert(!configure(nullptr, nullptr, nullptr, 1));
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const partout_socket_descriptor invalid = INVALID_SOCKET;
    assert(!configure(nullptr, nullptr, &invalid, 1));
    WSACleanup();
}
} // namespace

namespace Partout {
struct ChannelTests final {
    static void ReplaceTun();
};

void ChannelTests::ReplaceTun() {
    Channel channel{winrt::Windows::Networking::Vpn::VpnChannel{nullptr}};
    auto first = std::make_unique<Tun>(channel);
    auto next = std::make_unique<Tun>(channel);
    assert(!channel.tun_);
    channel.Attach(*first);
    uint8_t byte = 42;
    assert(first->Write(nullptr, 1) == -1 && GetLastError() == ERROR_INVALID_PARAMETER);
    assert(first->Write(&byte, 0) == -1 && GetLastError() == ERROR_INVALID_PARAMETER);

    // Replacement must wait for the entire receive batch.
    std::unique_lock batch(channel.receive_mutex_);
    std::promise<void> started;
    auto ready = started.get_future();
    auto replacement = std::async(std::launch::async, [&] {
        started.set_value();
        channel.Attach(*next);
    });
    ready.wait();
    assert(replacement.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    channel.tun_->Push(&byte, 1);
    batch.unlock();
    replacement.get();
    assert(first->Read(&byte, 1) == 1 && byte == 42);
    assert(first->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    first.reset();
    assert(WaitForSingleObject(next->Handle(), 0) == WAIT_TIMEOUT);
    assert(next->Read(&byte, 1) == PartoutIOWouldBlock);
    assert(channel.tun_ == next.get());
    channel.tun_->Push(&byte, 1);
    assert(next->Read(&byte, 1) == 1 && byte == 42);

    channel.StopAsync();
    assert(!channel.tun_);
    assert(next->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    {
        auto reopened = std::make_unique<Tun>(channel);
        channel.Attach(*reopened);
        assert(channel.tun_ == reopened.get());
        assert(next->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    }
    assert(!channel.tun_);
}
} // namespace Partout

int main() {
    winrt::init_apartment();
    LoopbackMarkers();
    ReceivePackets();
    QueueBounds();
    Partout::ChannelTests::ReplaceTun();
    SocketPolicy();
}
