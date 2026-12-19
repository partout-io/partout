// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include "backend/LoopbackSignal.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#include "backend/Platform.h"
#include "backend/Tun.h"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace {
void LoopbackMarkers() {
    using namespace std::chrono_literals;
    constexpr char TestMarker = '\xA5';
    auto signal = std::make_shared<Partout::LoopbackSignal>(TestMarker);
    const auto port = signal->Bind();
    winrt::Windows::Networking::Sockets::DatagramSocket receiver;
    auto received = std::make_shared<std::promise<void>>();
    auto first = received->get_future();
    auto second = std::make_shared<std::promise<void>>();
    auto next = second->get_future();
    auto count = std::make_shared<std::atomic_uint>(0);
    receiver.MessageReceived([received, second, count](auto const &, auto const &args) {
        const auto reader = args.GetDataReader();
        assert(reader.UnconsumedBufferLength() == 1 && static_cast<char>(reader.ReadByte()) == TestMarker);
        const auto index = count->fetch_add(1);
        if (index == 0) received->set_value();
        if (index == 1) second->set_value();
    });
    receiver.ConnectAsync(winrt::Windows::Networking::HostName{L"127.0.0.1"}, winrt::to_hstring(port)).get();
    signal->Connect(static_cast<uint16_t>(std::stoul(receiver.Information().LocalPort().c_str())));
    // Stand in for VpnChannel's send path with the connected WinRT socket.
    Partout::LoopbackSignal::Start(signal, [receiver](char marker) {
        winrt::Windows::Storage::Streams::DataWriter writer{receiver.OutputStream()};
        writer.WriteByte(marker);
        const auto written = writer.StoreAsync().get();
        assert(written == 1);
        writer.DetachStream();
    }, 100ms);
    assert(first.wait_for(2s) == std::future_status::ready);
    assert(next.wait_for(2s) == std::future_status::ready);
    signal->Stop();
    const auto stopped = count->load();
    std::this_thread::sleep_for(300ms);
    assert(count->load() == stopped);
    receiver.Close();
}

void ReceivePackets() {
    auto queue = std::make_unique<Partout::ReceiveQueue>();
    uint8_t bytes[2]{1, 2};
    assert(queue->Read(bytes, sizeof(bytes)) == PartoutIOWouldBlock);
    assert(WaitForSingleObject(queue->Handle(), 0) == WAIT_TIMEOUT);
    queue->Push(bytes, sizeof(bytes));
    queue->Push(bytes + 1, 1);
    bytes[0] = 0;
    assert(queue->Read(bytes, 1) == -1);
    assert(GetLastError() == ERROR_INSUFFICIENT_BUFFER);
    assert(queue->Read(bytes, sizeof(bytes)) == 2);
    assert(bytes[0] == 1 && bytes[1] == 2);
    assert(WaitForSingleObject(queue->Handle(), 0) == WAIT_OBJECT_0);
    assert(queue->Read(bytes, sizeof(bytes)) == 1 && bytes[0] == 2);
    assert(WaitForSingleObject(queue->Handle(), 0) == WAIT_TIMEOUT);
}

void QueueBounds() {
    auto queue = std::make_unique<Partout::ReceiveQueue>();
    std::array<uint8_t, 4096> packet{};
    for (unsigned i = 0; i < 129; ++i) {
        packet[0] = static_cast<uint8_t>(i);
        queue->Push(packet.data(), 1);
    }
    for (unsigned i = 0; i < 128; ++i) {
        assert(queue->Read(packet.data(), packet.size()) == 1 && packet[0] == i);
    }
    assert(queue->Read(packet.data(), packet.size()) == PartoutIOWouldBlock);

    // Fill the byte ring from a nonzero offset so the final packet wraps.
    for (unsigned i = 0; i < 65; ++i) {
        packet.fill(static_cast<uint8_t>(i));
        queue->Push(packet.data(), packet.size());
    }
    for (unsigned i = 0; i < 64; ++i) {
        assert(queue->Read(packet.data(), packet.size()) == 4096);
        assert(packet.front() == i && packet.back() == i);
    }
    assert(WaitForSingleObject(queue->Handle(), 0) == WAIT_TIMEOUT);
}

void ReplaceTun() {
    Partout::Tun::State state{winrt::Windows::Networking::Vpn::VpnChannel{nullptr}};
    auto first = std::make_unique<Partout::Tun>(state);
    auto next = std::make_unique<Partout::Tun>(state);
    assert(!state.tun);
    state.SetTun(first.get());
    uint8_t byte = 42;

    // Replacement must wait for the entire receive batch.
    std::unique_lock batch(state.receive_mutex);
    std::promise<void> started;
    auto ready = started.get_future();
    auto replacement = std::async(std::launch::async, [&] {
        started.set_value();
        state.SetTun(next.get());
    });
    ready.wait();
    assert(replacement.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    state.tun->Push(&byte, 1);
    batch.unlock();
    replacement.get();
    assert(first->Read(&byte, 1) == 1 && byte == 42);
    assert(first->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    first.reset();
    assert(WaitForSingleObject(next->Handle(), 0) == WAIT_TIMEOUT);
    assert(next->Read(&byte, 1) == PartoutIOWouldBlock);
    assert(state.tun == next.get());
    state.tun->Push(&byte, 1);
    assert(next->Read(&byte, 1) == 1 && byte == 42);

    state.SetTun(nullptr);
    assert(!state.tun);
    assert(next->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    {
        auto reopened = std::make_unique<Partout::Tun>(state);
        state.SetTun(reopened.get());
        assert(state.tun == reopened.get());
        assert(next->Write(&byte, 1) == -1 && GetLastError() == ERROR_OPERATION_ABORTED);
    }
    assert(!state.tun);
}

void SocketPolicy() {
    const auto configure = Partout::ControllerFunctions().configure_sockets;
    assert(configure(nullptr, nullptr, nullptr, 0));
    assert(!configure(nullptr, nullptr, nullptr, 1));
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const partout_socket_descriptor invalid = INVALID_SOCKET;
    assert(!configure(nullptr, nullptr, &invalid, 1));
    WSACleanup();
}
} // namespace

int main() {
    winrt::init_apartment();
    LoopbackMarkers();
    ReceivePackets();
    QueueBounds();
    ReplaceTun();
    SocketPolicy();
}
