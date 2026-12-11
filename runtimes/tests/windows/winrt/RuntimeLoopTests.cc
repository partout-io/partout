// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <objbase.h>
#include "backend/ABI.h"
#include "backend/RuntimeLoop.h"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {

void MarkDone(void *context) {
    *static_cast<bool *>(context) = true;
}

// Native cases from tests/net/{io,loop_worker,looper}.zig before 66d889e9.
template <typename T> void WaitFor(const std::atomic<T> &value, T expected) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (value.load() != expected) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

struct Transport final {
    partout_transport *api;

    Transport(
        Partout::RuntimeLoop &loop, const char *host = "0.0.0.0",
        partout_socket_proto proto = PartoutSocketProtoUDP, uint16_t port = 0,
        bool unconnected = true, bool dual_stack = false
    ) {
        partout_socket_open_options options{};
        options.unconnected = unconnected;
        options.dual_stack = dual_stack;
        options.timeout_ms = 5000;
        api = Partout::ABI::ConnectOnLoop(&loop, host, proto, port, &options);
        assert(api);
    }

    ~Transport() {
        api->release(api->context);
    }

    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;

    partout_socket_address Address() const {
        partout_socket_address address{};
        assert(api->local_address(api->context, &address));
        return address;
    }

    bool Subscribe(partout_transport_receive callback, void *context = nullptr) {
        return api->subscribe(api->context, callback, context);
    }

    int32_t Write(const uint8_t *bytes, size_t size, const partout_socket_address *destination = nullptr) {
        return api->write(api->context, bytes, size, destination);
    }
};

partout_socket_address Loopback(uint16_t port) {
    partout_socket_address address{};
    address.family = 4;
    address.address[0] = 127;
    address.address[3] = 1;
    address.port = port;
    return address;
}

void LocalAddresses(Partout::RuntimeLoop &loop) {
    for (int mode = 0; mode < 3; ++mode) {
        Transport socket(loop, mode == 0 ? "0.0.0.0" : "::", PartoutSocketProtoUDP, 0, true, mode == 2);
        const auto address = socket.Address();
        assert(address.family == (mode == 0 ? 4 : 6));
        assert(address.port != 0);
        assert(address.scope_id == 0);
        for (auto byte : address.address) {
            assert(byte == 0);
        }
        const auto again = socket.Address();
        assert(address.family == again.family && address.port == again.port);
        assert(address.scope_id == again.scope_id);
        assert(std::memcmp(address.address, again.address, sizeof(address.address)) == 0);
    }
    Transport connected(loop, "127.0.0.1", PartoutSocketProtoUDP, 9, false);
    const auto address = connected.Address();
    const auto expected = Loopback(address.port);
    assert(address.family == 4 && address.port != 0);
    assert(std::memcmp(address.address, expected.address, 4) == 0);
}

void UninitializedWriter(Partout::RuntimeLoop &loop) {
    Transport receiver(loop);
    Transport sender(loop);
    const auto destination = Loopback(receiver.Address().port);
    std::atomic<unsigned> received{0};
    const auto receive = [](void *raw, const uint8_t *bytes, size_t size,
                            const partout_socket_address *, int32_t code
    ) {
        auto &result = *static_cast<std::atomic<unsigned> *>(raw);
        const unsigned bit = code == 0 && size == 1 && bytes[0] >= 'a' && bytes[0] <= 'c'
            ? 1u << (bytes[0] - 'a') : 8;
        result.fetch_or(bit);
        return true;
    };
    assert(receiver.Subscribe(receive, &received));
    std::thread writer([&] {
        APTTYPE before;
        APTTYPEQUALIFIER before_qualifier;
        assert(SUCCEEDED(CoGetApartmentType(&before, &before_qualifier)));
        uint8_t payload = 0;
        for (const auto byte : {'a', 'b', 'c'}) {
            payload = static_cast<uint8_t>(byte);
            assert(sender.Write(&payload, 1, &destination) == 0);
        }
        payload = 'x'; // Submitted buffers already own their bytes.
        APTTYPE after;
        APTTYPEQUALIFIER after_qualifier;
        assert(SUCCEEDED(CoGetApartmentType(&after, &after_qualifier)));
        // The runtime keeps the MTA alive without initializing this thread.
        assert(before == APTTYPE_MTA && before_qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA);
        assert(before == after && before_qualifier == after_qualifier);
    });
    writer.join();
    WaitFor(received, 7u);
    assert(receiver.Subscribe(nullptr));
}

struct BlockingReceiver final {
    std::atomic<unsigned> calls{0};
    std::atomic<bool> entered{false};
    std::atomic<bool> released{false};

    static bool Receive(void *raw, const uint8_t *, size_t, const partout_socket_address *, int32_t code) {
        assert(code == 0);
        auto &self = *static_cast<BlockingReceiver *>(raw);
        ++self.calls;
        self.entered = true;
        WaitFor(self.released, true);
        return true;
    }
};

void ReceiveRemoval(Partout::RuntimeLoop &loop) {
    Transport receiver(loop);
    Transport sender(loop);
    const auto destination = Loopback(receiver.Address().port);
    BlockingReceiver probe;
    assert(receiver.Subscribe(BlockingReceiver::Receive, &probe));
    const uint8_t payload = 42;
    assert(sender.Write(&payload, 1, &destination) == 0);
    WaitFor(probe.entered, true);
    std::atomic<bool> started{false};
    std::atomic<bool> done{false};
    std::thread removal([&] {
        started = true;
        assert(receiver.Subscribe(nullptr));
        done = true;
    });
    WaitFor(started, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(!done.load());
    probe.released = true;
    WaitFor(done, true);
    removal.join();
    BlockingReceiver replacement;
    replacement.released = true;
    assert(receiver.Subscribe(BlockingReceiver::Receive, &replacement));
    assert(sender.Write(&payload, 1, &destination) == 0);
    WaitFor(replacement.entered, true);
    assert(receiver.Subscribe(nullptr));
    assert(probe.calls == 1 && replacement.calls == 1);
}

void WriteFailures(Partout::RuntimeLoop &loop) {
    Transport socket(loop);
    auto destination = Loopback(1194);
    auto invalid = destination;
    invalid.family = 6;
    std::memset(invalid.address, 0, sizeof(invalid.address));
    invalid.address[15] = 1;
    const uint8_t byte = 0;
    assert(socket.Write(&byte, 1, &invalid) != 0);
    struct Failure final {
        std::atomic<bool> received{false};
        std::atomic<int32_t> code{0};
    } failure;
    const auto receive = [](void *raw, const uint8_t *, size_t, const partout_socket_address *, int32_t code) {
        auto &failure = *static_cast<Failure *>(raw);
        failure.code = code;
        failure.received = true;
        return false;
    };
    assert(socket.Subscribe(receive, &failure));
    std::atomic<unsigned> rejected_calls{0};
    const auto rejected = [](void *raw, const uint8_t *, size_t, const partout_socket_address *, int32_t) {
        ++*static_cast<std::atomic<unsigned> *>(raw);
        return false;
    };
    assert(!socket.Subscribe(rejected, &rejected_calls));
    // Oversized UDP is accepted for submission, then fails asynchronously.
    std::array<uint8_t, 65536> payload{};
    assert(socket.Write(payload.data(), payload.size(), &destination) == 0);
    WaitFor(failure.received, true);
    assert(failure.code != 0);
    assert(rejected_calls == 0);
    assert(socket.Write(&byte, 1, &destination) == failure.code);
    socket.api->stop(socket.api->context);
    assert(socket.Write(&byte, 1, &destination) == E_ABORT);
    assert(socket.Subscribe(nullptr));
}

struct TcpReceiver final {
    std::atomic<unsigned> reads{0};
    std::atomic<unsigned> failures{0};

    static bool Receive(void *raw, const uint8_t *bytes, size_t size,
                        const partout_socket_address *, int32_t code
    ) {
        auto &self = *static_cast<TcpReceiver *>(raw);
        if (code != 0) {
            ++self.failures;
            return false;
        }
        assert(size == 1);
        assert(bytes[0] == 'x' + self.reads.load());
        return ++self.reads != 1;
    }
};

void TcpOwnershipAndResume(Partout::RuntimeLoop &loop) {
    WSADATA data;
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const auto listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(listener != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(listener, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0);
    assert(listen(listener, 1) == 0);
    int address_length = sizeof(address);
    assert(getsockname(listener, reinterpret_cast<sockaddr *>(&address), &address_length) == 0);
    SOCKET peer = INVALID_SOCKET;
    {
        Transport client(loop, "127.0.0.1", PartoutSocketProtoTCP, ntohs(address.sin_port), false);
        peer = accept(listener, nullptr, nullptr);
        assert(peer != INVALID_SOCKET);
        const DWORD timeout = 5000;
        assert(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout)) == 0);
        TcpReceiver receiver;
        assert(client.Subscribe(TcpReceiver::Receive, &receiver));
        std::array<uint8_t, 16 * 1024> outgoing;
        for (unsigned index = 0; index < 32; ++index) {
            outgoing.fill(static_cast<uint8_t>(index));
            assert(client.Write(outgoing.data(), outgoing.size()) == 0);
        }
        outgoing.fill(255);
        std::array<char, 16 * 1024> incoming;
        size_t received = 0;
        while (received < outgoing.size() * 32) {
            const auto count = recv(peer, incoming.data(), static_cast<int>(incoming.size()), 0);
            assert(count > 0);
            for (int index = 0; index < count; ++index) {
                assert(static_cast<uint8_t>(incoming[index]) == received / outgoing.size());
                ++received;
            }
        }
        assert(send(peer, "x", 1, 0) == 1);
        WaitFor(receiver.reads, 1u);
        assert(send(peer, "y", 1, 0) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        assert(receiver.reads == 1);
        assert(client.api->resume(client.api->context));
        WaitFor(receiver.reads, 2u);
        assert(send(peer, "z", 1, 0) == 1);
        WaitFor(receiver.reads, 3u);
        assert(client.Subscribe(nullptr));
        assert(receiver.failures == 0);
    }
    loop.Drain();
    char byte;
    assert(recv(peer, &byte, 1, 0) == 0);
    closesocket(peer);
    closesocket(listener);
    WSACleanup();
}

} // namespace

int main() {
    assert(Partout::RuntimeLoop::Current() == nullptr);
    const partout_socket_open_options options{};
    assert(Partout::ABI::ConnectOnLoop(nullptr, "127.0.0.1", PartoutSocketProtoUDP, 9, &options) == nullptr);
    for (int attempt = 0; attempt < 3; ++attempt) {
        bool done = false;
        auto loop = std::make_unique<Partout::RuntimeLoop>();
        bool duplicate_rejected = false;
        try {
            Partout::RuntimeLoop duplicate;
        } catch (const std::runtime_error &) {
            duplicate_rejected = true;
        }
        assert(duplicate_rejected);
        assert(Partout::RuntimeLoop::Current() == loop.get());
        assert(Partout::ABI::SubmitLoop(loop.get(), MarkDone, &done));
        Partout::ABI::DrainLoop(loop.get());
        assert(done);
        done = false;
        assert(Partout::ABI::SubmitLoop(loop.get(), MarkDone, &done));
        loop.reset();
        assert(done);
        assert(Partout::RuntimeLoop::Current() == nullptr);
    }
    Partout::RuntimeLoop loop;
    LocalAddresses(loop);
    UninitializedWriter(loop);
    ReceiveRemoval(loop);
    WriteFailures(loop);
    TcpOwnershipAndResume(loop);
}
