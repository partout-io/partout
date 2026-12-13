// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include "backend/Platform.h"
#include "backend/ReceiveQueue.h"
#include <array>
#include <cassert>
#include <memory>

namespace {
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
    ReceivePackets();
    QueueBounds();
    SocketPolicy();
}
