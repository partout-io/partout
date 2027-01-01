// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "NetworkSettings.h"
#include "NetworkSettingsAPI.h"
#include "helpers.h"
#include <partout/platform.h>
#include <partout/shared/Log.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int addedAddresses, removedAddresses, addedRoutes, removedRoutes, dnsWrites, interfaceWrites;
bool failDns, failRoute, existingAddress;
bool failDelete, failSocket;
int socketFamily = AF_INET;
DWORD ipv6_only;
int socketWrites;
std::wstring applied_dns;
ULONG applied_mtu;
std::string last_error;
ULONG route_status4, route_status6;
ULONG gateway4, gateway6_scope;
UCHAR gateway6;
bool missing_interface, fail_monitor;
int cancellations;
PIPFORWARD_CHANGE_CALLBACK route_callback;
PIPINTERFACE_CHANGE_CALLBACK interface_callback;
void *notification_context;
const char *settings = R"({
 "profile":{"id":"696F9011-BA2D-455F-A7BF-AD74874FD4F4","name":"test",
 "activeModulesIds":["ip","dns"],"modules":[
 {"type":"IP","value":{"id":"ip","mtu":1420,"ipv4":{"subnets":["192.0.2.2/24"],"includedRoutes":[{}],"excludedRoutes":[]}}},
 {"type":"DNS","value":{"id":"dns","protocolType":{"type":"cleartext"},"servers":["192.0.2.1"]}}
 ]},"originalModuleId":"ip"
})";
Partout::Wintun::NetworkSettingsAPI FakeAPI() {
    Partout::Wintun::NetworkSettingsAPI api;
    api.NotifyRouteChange2 = [](ADDRESS_FAMILY family, PIPFORWARD_CHANGE_CALLBACK callback,
                               void *context, BOOLEAN initial, HANDLE *handle) -> NETIO_STATUS {
        assert(family == AF_UNSPEC && !initial);
        route_callback = callback;
        notification_context = context;
        *handle = reinterpret_cast<HANDLE>(1);
        return NO_ERROR;
    };
    api.NotifyIpInterfaceChange = [](ADDRESS_FAMILY family, PIPINTERFACE_CHANGE_CALLBACK callback,
                                    void *context, BOOLEAN initial, HANDLE *handle) -> NETIO_STATUS {
        assert(family == AF_UNSPEC && !initial && context == notification_context);
        if (fail_monitor) return ERROR_ACCESS_DENIED;
        interface_callback = callback;
        *handle = reinterpret_cast<HANDLE>(2);
        return NO_ERROR;
    };
    api.CancelMibChangeNotify2 = [](HANDLE handle) -> NETIO_STATUS {
        ++cancellations;
        // Simulate a callback already queued when cancellation begins.
        if (handle == reinterpret_cast<HANDLE>(1)) {
            route_callback(notification_context, nullptr, MibParameterNotification);
            route_callback = nullptr;
        } else {
            interface_callback(notification_context, nullptr, MibParameterNotification);
            interface_callback = nullptr;
        }
        return NO_ERROR;
    };
    api.GetIpForwardTable2 = [](ADDRESS_FAMILY family, PMIB_IPFORWARD_TABLE2 *result) -> NETIO_STATUS {
        const auto status = family == AF_INET ? route_status4 : route_status6;
        if (status) return status;
        *result = static_cast<PMIB_IPFORWARD_TABLE2>(pp_alloc(sizeof(MIB_IPFORWARD_TABLE2)));
        (*result)->NumEntries = 1;
        auto &row = (*result)->Table[0];
        row.InterfaceIndex = 7;
        row.InterfaceLuid.Value = 7;
        row.DestinationPrefix.Prefix.si_family = family;
        row.NextHop.si_family = family;
        if (family == AF_INET) {
            row.NextHop.Ipv4.sin_addr.s_addr = gateway4;
        } else {
            row.NextHop.Ipv6.sin6_addr.u.Byte[15] = gateway6;
            row.NextHop.Ipv6.sin6_scope_id = gateway6_scope;
        }
        return NO_ERROR;
    };
    api.FreeMibTable = [](PVOID table) {
        pp_free(table);
    };
    api.GetIfEntry2 = [](PMIB_IF_ROW2 row) -> NETIO_STATUS {
        row->OperStatus = IfOperStatusUp;
        row->Type = IF_TYPE_ETHERNET_CSMACD;
        return NO_ERROR;
    };
    api.GetIpInterfaceEntry = [](PMIB_IPINTERFACE_ROW row) -> NETIO_STATUS {
        row->NlMtu = 1500;
        row->Metric = 25;
        return NO_ERROR;
    };
    api.SetIpInterfaceEntry = [](PMIB_IPINTERFACE_ROW row) -> NETIO_STATUS {
        ++interfaceWrites;
        if (missing_interface) return ERROR_FILE_NOT_FOUND;
        applied_mtu = row->NlMtu;
        return NO_ERROR;
    };
    api.ConvertInterfaceLuidToGuid = [](const NET_LUID *, GUID *guid) -> NETIO_STATUS {
        *guid = {};
        return NO_ERROR;
    };
    api.CreateUnicastIpAddressEntry = [](const MIB_UNICASTIPADDRESS_ROW *row) -> NETIO_STATUS {
        assert(row->OnLinkPrefixLength == (row->Address.si_family == AF_INET ? 24 : 64));
        if (existingAddress) return ERROR_OBJECT_ALREADY_EXISTS;
        ++addedAddresses;
        return NO_ERROR;
    };
    api.DeleteUnicastIpAddressEntry = [](const MIB_UNICASTIPADDRESS_ROW *) -> NETIO_STATUS {
        ++removedAddresses;
        return NO_ERROR;
    };
    api.CreateIpForwardEntry2 = [](const MIB_IPFORWARD_ROW2 *row) -> NETIO_STATUS {
        assert(row->DestinationPrefix.PrefixLength == 1 ||
               (row->DestinationPrefix.PrefixLength == 0 && row->InterfaceLuid.Value == 7));
        if (failRoute && addedRoutes == 1) return ERROR_ACCESS_DENIED;
        ++addedRoutes;
        return NO_ERROR;
    };
    api.DeleteIpForwardEntry2 = [](const MIB_IPFORWARD_ROW2 *) -> NETIO_STATUS {
        if (failDelete) return ERROR_ACCESS_DENIED;
        ++removedRoutes;
        return NO_ERROR;
    };
    api.GetInterfaceDnsSettings = [](GUID, DNS_INTERFACE_SETTINGS *value) -> DWORD {
        value->Flags = DNS_SETTING_NAMESERVER | DNS_SETTING_SEARCHLIST | DNS_SETTING_DOMAIN;
        return NO_ERROR;
    };
    api.FreeInterfaceDnsSettings = [](DNS_INTERFACE_SETTINGS *) {};
    api.SetInterfaceDnsSettings = [](GUID, const DNS_INTERFACE_SETTINGS *value) -> DWORD {
        ++dnsWrites;
        applied_dns = value->NameServer ? value->NameServer : L"";
        if (failDns && value->NameServer) return ERROR_ACCESS_DENIED;
        return NO_ERROR;
    };
    api.getsockopt = [](SOCKET, int, int option, char *value, int *) -> int {
        if (option == SO_PROTOCOL_INFOW) reinterpret_cast<WSAPROTOCOL_INFOW *>(value)->iAddressFamily = socketFamily;
        else if (option == IPV6_V6ONLY) *reinterpret_cast<DWORD *>(value) = ipv6_only;
        else return SOCKET_ERROR;
        return 0;
    };
    api.setsockopt = [](SOCKET, int level, int option, const char *value, int) -> int {
        assert(option == (level == IPPROTO_IP ? IP_UNICAST_IF : IPV6_UNICAST_IF));
        assert(*reinterpret_cast<const DWORD *>(value) == (level == IPPROTO_IP ? htonl(7) : 7));
        ++socketWrites;
        if (failSocket) {
            WSASetLastError(WSAEACCES);
            return SOCKET_ERROR;
        }
        return 0;
    };
    return api;
}

void Reset() {
    addedAddresses = removedAddresses = addedRoutes = removedRoutes = dnsWrites = interfaceWrites = 0;
    failDns = failRoute = existingAddress = failDelete = failSocket = false;
    socketWrites = 0;
    ipv6_only = 0;
    applied_dns.clear();
    applied_mtu = 0;
    route_status4 = route_status6 = NO_ERROR;
    gateway4 = gateway6 = gateway6_scope = 0;
    missing_interface = fail_monitor = false;
}

void TestNetworkLifecycle(const Partout::Wintun::NetworkSettingsAPI &api, NET_LUID luid) {
    for (const ULONG status : {ERROR_NOT_FOUND, ERROR_NOT_SUPPORTED}) {
        Reset();
        route_status6 = status;
        auto context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
        assert(NetworkSettingsReachable(context));
        assert(NetworkSettingsApply(context, luid, settings));
        socketFamily = AF_INET;
        const partout_socket_descriptor socket = 1;
        assert(NetworkSettingsConfigureSockets(context, &socket, 1));
        NetworkSettingsDestroy(context);
    }
    Reset();
    auto context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    assert(NetworkSettingsApply(context, luid, settings));
    missing_interface = true;
    NetworkSettingsClear(context);
    missing_interface = false;
    const auto writes = interfaceWrites;
    NetworkSettingsClear(context);
    assert(interfaceWrites == writes);
    assert(NetworkSettingsApply(context, luid, settings));
    NetworkSettingsDestroy(context);

    Reset();
    route_status4 = route_status6 = ERROR_NOT_FOUND;
    context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    std::vector<bool> events;
    partout_controller_delegate delegate{};
    delegate.ctx = &events;
    delegate.on_reachability = [](void *ctx, const partout_reachability *info) {
        static_cast<std::vector<bool> *>(ctx)->push_back(info->reachable);
    };
    NetworkSettingsSetDelegate(context, &delegate);
    assert(events == std::vector<bool>{false});
    route_status4 = NO_ERROR;
    route_callback(notification_context, nullptr, MibAddInstance);
    assert((events == std::vector<bool>{false, true}));
    interface_callback(notification_context, nullptr, MibParameterNotification);
    assert(events.size() == 2);
    route_status4 = ERROR_NOT_FOUND;
    interface_callback(notification_context, nullptr, MibDeleteInstance);
    assert((events == std::vector<bool>{false, true, false}));
    cancellations = 0;
    NetworkSettingsSetDelegate(context, nullptr);
    assert(cancellations == 2 && events.size() == 3);
    assert(!route_callback && !interface_callback);
    fail_monitor = true;
    NetworkSettingsSetDelegate(context, &delegate);
    assert(cancellations == 3 && !route_callback && events.size() == 3);
    fail_monitor = false;
    NetworkSettingsSetDelegate(context, &delegate);
    assert(events.size() == 4);
    NetworkSettingsDestroy(context);
    assert(cancellations == 5 && events.size() == 4);
}

void TestGatewayChanges(const Partout::Wintun::NetworkSettingsAPI &api) {
    Reset();
    auto context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    int events = 0;
    partout_controller_delegate delegate{};
    delegate.ctx = &events;
    delegate.on_reachability = [](void *ctx, const partout_reachability *info) {
        assert(info->reachable);
        ++*static_cast<int *>(ctx);
    };
    NetworkSettingsSetDelegate(context, &delegate);
    assert(events == 1);
    ++gateway4;
    route_callback(notification_context, nullptr, MibParameterNotification);
    assert(events == 2);
    ++gateway6;
    route_callback(notification_context, nullptr, MibParameterNotification);
    assert(events == 3);
    ++gateway6_scope;
    route_callback(notification_context, nullptr, MibParameterNotification);
    assert(events == 4);
    route_callback(notification_context, nullptr, MibParameterNotification);
    interface_callback(notification_context, nullptr, MibParameterNotification);
    assert(events == 4);
    NetworkSettingsDestroy(context);
}

void TestModuleResolution(const Partout::Wintun::NetworkSettingsAPI &api, NET_LUID luid) {
    const char *profile = R"({
      "profile":{"id":"test","name":"test",
        "activeModulesIds":["ip","dns","proxy","ondemand"],"modules":[
          {"type":"IP","value":{"id":"ip","mtu":1420,"ipv4":{
            "subnets":["192.0.2.2/24"],"includedRoutes":[{}],"excludedRoutes":[]}}},
          {"type":"DNS","value":{"id":"dns","protocolType":{"type":"cleartext"},"servers":["192.0.2.3"]}},
          {"type":"IP","value":{"id":"inactive","mtu":1}},
          {"type":"HTTPProxy","value":{"id":"proxy","proxy":"http://192.0.2.4:8080","bypassDomains":[]}},
          {"type":"OnDemand","value":{"id":"ondemand","policy":"any","withSSIDs":{},"withOtherNetworks":[]}}
        ]},
      "originalModuleId":"ip","modules":[
        {"type":"IP","value":{"id":"remote-ip","mtu":1400}},
        {"type":"DNS","value":{"id":"remote-dns","protocolType":{"type":"cleartext"},"servers":["192.0.2.5"]}}
      ]
    })";
    Reset();
    auto context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    assert(NetworkSettingsApply(context, luid, profile));
    // Remote MTU overlays the IP module without losing its addresses. The later
    // local DNS module overrides remote DNS; inactive modules are ignored.
    assert(applied_mtu == 1400 && applied_dns == L"192.0.2.3");
    assert(addedAddresses == 1 && addedRoutes == 2 && dnsWrites == 1);
    NetworkSettingsDestroy(context);
    assert(removedAddresses == 1 && removedRoutes == 2 && dnsWrites == 2);

    // Removing the local DNS module from the active list exposes remote DNS.
    std::string remote_dns = profile;
    const auto active_dns = remote_dns.find("\"dns\",");
    remote_dns.erase(active_dns, 6);
    Reset();
    context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    assert(NetworkSettingsApply(context, luid, remote_dns.c_str()));
    assert(applied_dns == L"192.0.2.5");
    NetworkSettingsDestroy(context);
}
}

int main() {
    int unimplemented_logs = 0;
    partout_log_options logging{};
    logging.level = PartoutLogLevelNotice;
    logging.ctx = &unimplemented_logs;
    logging.callback = [](void *context, int level, const partout_log_context *, const char *message) {
        if (level == PartoutLogLevelError && std::string(message).find(" failed: ") != std::string::npos) {
            last_error = message;
        }
        if (std::string(message).find("is unimplemented") == std::string::npos) return;
        assert(level == PartoutLogLevelNotice);
        ++*static_cast<int *>(context);
    };
    partout_log_init(&logging);
    assert(std::string(Partout::Log::Sensitive("private-cause")) == "<redacted>");
    assert(partout_log_update(PartoutLogLevelNotice, true));
    assert(std::string(Partout::Log::Sensitive("private-cause")) == "private-cause");
    assert(partout_log_update(PartoutLogLevelNotice, false));
    assert(std::string(Partout::Log::Sensitive("private-cause")) == "<redacted>");
    assert(!partout_daemon_bindings_set_platform(nullptr));
    partout_daemon_bindings bindings{};
    const auto onStatus = [](void *, const char *) {};
    bindings.events.set_connection_status = onStatus;
    assert(partout_daemon_bindings_set_platform(&bindings));
    assert(bindings.events.set_connection_status == onStatus);
    assert(bindings.controller && bindings.controller_functions.set_tunnel && bindings.release);
    bindings.release(&bindings);
    assert(!bindings.controller);

    const auto api = FakeAPI();
    NET_LUID luid{};
    luid.Value = 99;
    TestNetworkLifecycle(api, luid);
    TestGatewayChanges(api);
    TestModuleResolution(api, luid);
    assert(unimplemented_logs == 4);
    auto context = Partout::Wintun::NetworkSettingsCreateWithAPI(api);
    Reset();
    assert(NetworkSettingsApply(context, luid, settings));
    assert(addedAddresses == 1 && addedRoutes == 2 && dnsWrites == 1);
    NetworkSettingsClear(context);
    assert(removedAddresses == 1 && removedRoutes == 2 && dnsWrites == 2 && interfaceWrites == 2);
    NetworkSettingsClear(context);
    assert(removedAddresses == 1 && removedRoutes == 2 && dnsWrites == 2);
    Reset();
    failDns = true;
    assert(!NetworkSettingsApply(context, luid, settings));
    assert(last_error == "Wintun settings failed: ioFailure");
    assert(removedAddresses == addedAddresses && removedRoutes == addedRoutes && dnsWrites == 2);
    Reset();
    failRoute = true;
    assert(!NetworkSettingsApply(context, luid, settings));
    assert(addedRoutes == 1 && removedRoutes == 1 && removedAddresses == 1);
    Reset();
    existingAddress = true;
    assert(NetworkSettingsApply(context, luid, settings));
    NetworkSettingsClear(context);
    assert(removedAddresses == 0);
    Reset();
    assert(!NetworkSettingsApply(context, luid, "{}"));
    assert(last_error == "Wintun settings failed: decoding");
    assert(addedAddresses == 0 && addedRoutes == 0);
    assert(!NetworkSettingsConfigureSockets(context, nullptr, 1));
    const partout_socket_descriptor socket = 1;
    assert(NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 1);
    socketFamily = AF_INET6;
    assert(NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 3);
    ipv6_only = 1;
    assert(NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 4);
    route_status6 = ERROR_NOT_FOUND;
    uint32_t ipv4_index, ipv6_index;
    assert(NetworkSettingsPhysicalInterfaces(context, &ipv4_index, &ipv6_index));
    assert(ipv4_index == 7 && ipv6_index == 0);
    assert(!NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 4);
    ipv6_only = 0;
    assert(NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 5); // IPv4 fallback on a dual-stack socket.
    route_status4 = ERROR_NOT_FOUND;
    assert(NetworkSettingsPhysicalInterfaces(context, &ipv4_index, &ipv6_index));
    assert(ipv4_index == 0 && ipv6_index == 0);
    assert(!NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(socketWrites == 5);
    route_status4 = route_status6 = NO_ERROR;
    failSocket = true;
    assert(!NetworkSettingsConfigureSockets(context, &socket, 1));
    assert(last_error == "Wintun socket configuration failed: ioFailure");
    Reset();
    std::string ipv6 = settings;
    ipv6.replace(ipv6.find("ipv4"), 4, "ipv6");
    ipv6.replace(ipv6.find("192.0.2.2/24"), 12, "2001:db8::2/64");
    ipv6.replace(ipv6.find("192.0.2.1"), 9, "2001:db8::1");
    assert(NetworkSettingsApply(context, luid, ipv6.c_str()));
    NetworkSettingsClear(context);
    assert(removedAddresses == 1 && removedRoutes == 2 && dnsWrites == 4);
    Reset();
    assert(NetworkSettingsApply(context, luid, settings));
    failDelete = true;
    NetworkSettingsClear(context);
    assert(removedRoutes == 0);
    failDelete = false;
    NetworkSettingsClear(context);
    assert(removedRoutes == 2);
    Reset();
    std::string excluded = settings;
    const auto offset = excluded.find("\"excludedRoutes\":[]");
    excluded.replace(offset, 19, "\"excludedRoutes\":[{\"destination\":\"0.0.0.0/0\"}]");
    assert(NetworkSettingsApply(context, luid, excluded.c_str()));
    assert(addedRoutes == 1); // An excluded default must suppress every tunnel route.
    NetworkSettingsClear(context);
    assert(removedRoutes == 1);
    NetworkSettingsDestroy(context);

    // Real Windows socket configuration, without sending packets or changing routes.
    WSADATA data{};
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    context = NetworkSettingsCreate();
    assert(context);
    if (NetworkSettingsReachable(context)) {
        const SOCKET native = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        assert(native != INVALID_SOCKET);
        const partout_socket_descriptor descriptor = native;
        assert(NetworkSettingsConfigureSockets(context, &descriptor, 1));
        DWORD index = 0;
        int size = sizeof(index);
        assert(getsockopt(native, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<char *>(&index), &size) == 0);
        assert(index != 0);
        closesocket(native);
        std::puts("Native Windows IPv4 transport bypass passed");
    }
    NetworkSettingsDestroy(context);
    WSACleanup();
    partout_log_init(nullptr);
}
