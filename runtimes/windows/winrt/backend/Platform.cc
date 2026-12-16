// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <ipifcons.h>
#include "Platform.h"
#include "TunnelController.h"
#include <partout/Log.h>

#include <limits>
#include <memory>

namespace {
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
};

// VpnChannel does not supply a Wintun LUID to exclude. Restrict default routes
// to the same physical interface types as NetworkMonitor.
DWORD PhysicalIndex(ADDRESS_FAMILY family) {
    MIB_IPFORWARD_TABLE2 *table = nullptr;
    const auto status = GetIpForwardTable2(family, &table);
    if (status == ERROR_NOT_FOUND || status == ERROR_NOT_SUPPORTED) return 0;
    if (status != NO_ERROR) throw winrt::hresult_error(HRESULT_FROM_WIN32(status));
    const std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(&FreeMibTable)> routes(table, FreeMibTable);
    DWORD index = 0;
    auto metric = (std::numeric_limits<uint64_t>::max)();
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto &route = table->Table[i];
        if (route.DestinationPrefix.PrefixLength || !route.ValidLifetime) continue;
        MIB_IF_ROW2 adapter{};
        adapter.InterfaceLuid = route.InterfaceLuid;
        if (GetIfEntry2(&adapter) || adapter.OperStatus != IfOperStatusUp) continue;
        if (adapter.Type != IF_TYPE_ETHERNET_CSMACD && adapter.Type != IF_TYPE_IEEE80211 &&
            adapter.Type != IF_TYPE_WWANPP && adapter.Type != IF_TYPE_WWANPP2) continue;
        MIB_IPINTERFACE_ROW ip{};
        InitializeIpInterfaceEntry(&ip);
        ip.Family = family;
        ip.InterfaceLuid = route.InterfaceLuid;
        if (GetIpInterfaceEntry(&ip) || !ip.Connected) continue;
        const auto cost = static_cast<uint64_t>(route.Metric) + ip.Metric;
        if (cost < metric) {
            metric = cost;
            index = route.InterfaceIndex;
        }
    }
    return index;
}

void CheckSocket(int result) {
    if (result == SOCKET_ERROR) throw winrt::hresult_error(HRESULT_FROM_WIN32(WSAGetLastError()));
}

bool ConfigureSockets(const partout_socket_descriptor *sockets, size_t count) {
    if (!count) return true;
    if (!sockets) return false;
    const DWORD v4 = PhysicalIndex(AF_INET);
    const DWORD v6 = PhysicalIndex(AF_INET6);
    Partout::Log::AppendDebug("Partout: physical interface indices: IPv4=%lu, IPv6=%lu", v4, v6);
    for (size_t i = 0; i < count; ++i) {
        const SOCKET socket = static_cast<SOCKET>(sockets[i]);
        WSAPROTOCOL_INFOW protocol{};
        int length = sizeof(protocol);
        CheckSocket(getsockopt(socket, SOL_SOCKET, SO_PROTOCOL_INFOW, reinterpret_cast<char *>(&protocol), &length));
        if (protocol.iAddressFamily == AF_INET6) {
            DWORD only = 1;
            length = sizeof(only);
            CheckSocket(getsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<char *>(&only), &length));
            if (!v6 && (only || !v4)) return false;
            if (v6) {
                CheckSocket(setsockopt(socket, IPPROTO_IPV6, IPV6_UNICAST_IF, reinterpret_cast<const char *>(&v6), sizeof(v6)));
            }
            if (only || !v4) continue;
        } else if (protocol.iAddressFamily != AF_INET || !v4) {
            return false;
        }
        // Winsock takes the IPv4 index in network order, including on dual-stack sockets.
        const DWORD index = htonl(v4);
        CheckSocket(setsockopt(socket, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char *>(&index), sizeof(index)));
    }
    return true;
}
} // namespace

namespace Partout {
partout_controller_functions ControllerFunctions() {
    partout_controller_functions functions{};
    functions.set_delegate = [](void *raw, const partout_controller_delegate *delegate) {
        auto controller = static_cast<Partout::TunnelController *>(raw);
        if (!controller) return;
        if (!delegate) {
            controller->Monitor().Stop();
            return;
        }
        controller->Monitor().Start([callbacks = *delegate](bool reachable, bool changed) {
            Log::AppendInfo("Partout: physical network changed: reachable=%s, refresh=%s",
                reachable ? "true" : "false", changed ? "true" : "false"
            );
            const partout_reachability info{reachable};
            if (callbacks.on_reachability) callbacks.on_reachability(callbacks.ctx, &info);
            // Notify the daemon that the available physical path has changed.
            if (changed && reachable && callbacks.on_better_path)
                callbacks.on_better_path(callbacks.ctx);
        });
    };
    functions.set_tunnel = [](void *raw, const char *, const char *json) -> partout_tun {
        auto controller = static_cast<Partout::TunnelController *>(raw);
        if (!controller) return nullptr;
        try {
            auto tun = controller->Open(json);
            if (!tun) return nullptr;
            const auto wrapped = partout_tun_wrap_callbacks(tun.get(), &TunCallbacks);
            if (wrapped) tun.release();
            return wrapped;
        } catch (...) {
            Log::AppendError("Partout: channel open failed: HRESULT=0x%08x",
                static_cast<unsigned>(winrt::to_hresult().value)
            );
            return nullptr;
        }
    };
    functions.report_snapshot = [](void *, const char *) {
        // FIXME: ###, Report tunnel snapshots.
    };
    functions.set_environment_value = [](void *, const char *, const char *) {
        // FIXME: ###, Apply environment values.
    };
    functions.clear_tunnel = [](void *raw, bool kill_switch) {
        // FIXME: ###, Implement kill switch support.
        if (kill_switch) Log::AppendNotice("Partout: kill switch not implemented");
        if (auto controller = static_cast<Partout::TunnelController *>(raw)) controller->Close();
    };
    functions.cancel_tunnel = [](void *, const char *) {
        // FIXME: ###, Cancel the tunnel connection.
    };
    functions.configure_sockets = [](
        void *, const partout_reachability *, const partout_socket_descriptor *sockets, size_t count
    ) {
        try {
            return ConfigureSockets(sockets, count);
        } catch (...) {
            Log::AppendError("Partout: socket configuration failed: HRESULT=0x%08x",
                static_cast<unsigned>(winrt::to_hresult().value)
            );
            return false;
        }
    };
    return functions;
}
} // namespace Partout
