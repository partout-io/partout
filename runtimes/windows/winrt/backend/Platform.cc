// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "../../SocketPolicy.h"
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <system_error>
#include "NetworkMonitor.h"
#include "Platform.h"
#include "Tun.h"
#include <partout/Log.h>

namespace {
// Only bind families available on the profile chosen by NetworkMonitor.
DWORD InterfaceIndex(NET_LUID adapter, ADDRESS_FAMILY family) {
    MIB_IPINTERFACE_ROW row{};
    InitializeIpInterfaceEntry(&row);
    row.InterfaceLuid = adapter;
    row.Family = family;
    return GetIpInterfaceEntry(&row) == NO_ERROR && row.Connected ? row.InterfaceIndex : 0;
}

bool PhysicalInterfaces(void *, uint32_t *ipv4, uint32_t *ipv6) {
    try {
        const auto profile = Partout::NetworkMonitor::PhysicalProfile();
        if (!profile) return false;
        const GUID id = profile.NetworkAdapter().NetworkAdapterId();
        NET_LUID adapter{};
        if (ConvertInterfaceGuidToLuid(&id, &adapter) != NO_ERROR) return false;
        *ipv4 = InterfaceIndex(adapter, AF_INET);
        *ipv6 = InterfaceIndex(adapter, AF_INET6);
        return true;
    } catch (...) {
        Partout::Log::AppendError("Partout: physical interface lookup failed");
        return false;
    }
}

const partout_tun_callbacks TunCallbacks{
    .read = [](void *ctx, uint8_t *dst, size_t len) {
        return static_cast<Partout::Tun *>(ctx)->Read(dst, len);
    },
    .write = [](void *ctx, const uint8_t *src, size_t len) {
        return static_cast<Partout::Tun *>(ctx)->Write(src, len);
    },
    .close = [](void *ctx) {
        delete static_cast<Partout::Tun *>(ctx);
    },
    .watch = [](void *ctx) {
        return reinterpret_cast<intptr_t>(static_cast<Partout::Tun *>(ctx)->Handle());
    },
    .physical_interfaces = PhysicalInterfaces,
};
} // namespace

namespace Partout::WinRT {
partout_tun WrapTun(std::unique_ptr<Tun> tun) noexcept {
    if (!tun) return nullptr;
    const auto wrapped = partout_tun_wrap_callbacks(tun.get(), &TunCallbacks);
    if (wrapped) tun.release();
    return wrapped;
}

bool ConfigureSockets(
    void *,
    const partout_reachability *,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept {
    try {
        if (!count) return true;
        if (!sockets) return false;
        uint32_t ipv4, ipv6;
        if (!PhysicalInterfaces(nullptr, &ipv4, &ipv6)) return false;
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
} // namespace Partout::WinRT
