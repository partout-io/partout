// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "NetworkSettings.h"
#include "NetworkSettingsAPI.h"
#include <partout/models/TunnelRemoteInfoWrapper.h>
#include <partout/PartoutError.h>
#include <system_error>
#include <algorithm>
#include <charconv>
#include <cstring>
extern "C" {
#include <portable/common.h>
}
#include <limits>
#include <mutex>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {
void ThrowIfWindowsError(ULONG status);
void ThrowIfSocketError(int result);
void LogCurrentException(const char *operation) noexcept;
SOCKADDR_INET ParseIPAddress(const std::string &text, ADDRESS_FAMILY family);
IP_ADDRESS_PREFIX ParseIPPrefix(const std::string &text, ADDRESS_FAMILY family, bool network);
std::wstring UTF8ToWideString(const std::string &text);
const unsigned char *IPAddressBytes(const SOCKADDR_INET &address);
bool PrefixContains(const IP_ADDRESS_PREFIX &outer, const IP_ADDRESS_PREFIX &inner);
bool SamePhysicalRoute(const MIB_IPFORWARD_ROW2 &left, const MIB_IPFORWARD_ROW2 &right);

}

namespace Partout::Wintun {
class NetworkSettings final {
public:
    explicit NetworkSettings(const NetworkSettingsAPI &api = {}) : api_(api) {}

    ~NetworkSettings() {
        StopMonitoring();
        ClearUnlocked();
        if (ipv4_dns_changed_) api_.FreeInterfaceDnsSettings(&previous_dns_);
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        ClearUnlocked();
    }

    void SetDelegate(const partout_controller_delegate *delegate) {
        StopMonitoring();
        if (!delegate || !delegate->on_reachability) return;
        {
            std::lock_guard<std::mutex> lock(delegate_mutex_);
            delegate_ = *delegate;
            last_path_.reset();
        }
        try {
            ThrowIfWindowsError(api_.NotifyRouteChange2(AF_UNSPEC, RouteChanged, this, FALSE, &route_notification_));
            ThrowIfWindowsError(api_.NotifyIpInterfaceChange(AF_UNSPEC, InterfaceChanged, this, FALSE, &interface_notification_));
        } catch (...) {
            StopMonitoring();
            throw;
        }
        PublishReachability();
    }

    void Apply(NET_LUID adapter, const char *json) {
        Partout::Models::TunnelRemoteInfoWrapper info;
        try {
            info = Partout::Models::TunnelRemoteInfoWrapper::FromJson(Partout::Json::Parse(json));
        } catch (...) {
            throw PartoutError::FromCurrentException({Models::PartoutErrorCode::decoding});
        }
        std::lock_guard<std::mutex> lock(mutex_);
        Apply(info, adapter);
    }

    bool Configure(const partout_socket_descriptor *sockets, size_t count) {
        std::lock_guard<std::mutex> lock(mutex_);
        return ConfigureSockets(sockets, count);
    }

    bool Reachable() {
        std::lock_guard<std::mutex> lock(mutex_);
        return Physical(AF_INET).InterfaceLuid.Value || Physical(AF_INET6).InterfaceLuid.Value;
    }

private:
    NetworkSettingsAPI api_;
    std::mutex mutex_;
    std::mutex delegate_mutex_;
    partout_controller_delegate delegate_{};
    HANDLE route_notification_ = nullptr;
    HANDLE interface_notification_ = nullptr;
    std::optional<std::pair<MIB_IPFORWARD_ROW2, MIB_IPFORWARD_ROW2>> last_path_;
    NET_LUID luid_{};
    std::vector<MIB_IPFORWARD_ROW2> routes_;
    std::vector<MIB_UNICASTIPADDRESS_ROW> addresses_;
    std::vector<MIB_IPINTERFACE_ROW> interfaces_;
    MIB_IPFORWARD_ROW2 physical4_{};
    MIB_IPFORWARD_ROW2 physical6_{};
    GUID guid_{};
    DNS_INTERFACE_SETTINGS previous_dns_{};
    bool ipv4_dns_changed_ = false;
    bool ipv6_dns_changed_ = false;

    // Attachment and detachment are serialized by the controller owner. Never
    // cancel while holding a mutex needed by an in-flight Windows callback.
    void StopMonitoring() noexcept {
        {
            std::lock_guard<std::mutex> lock(delegate_mutex_);
            delegate_ = {};
        }
        for (auto *handle : {&route_notification_, &interface_notification_}) {
            if (!*handle) continue;
            const auto status = api_.CancelMibChangeNotify2(*handle);
            if (status) pp_clog_v(PPLogLevelError, "Wintun notification cancellation failed: %lu", status);
            *handle = nullptr;
        }
    }

    static void CALLBACK RouteChanged(void *context, MIB_IPFORWARD_ROW2 *, MIB_NOTIFICATION_TYPE) {
        static_cast<NetworkSettings *>(context)->PublishReachability();
    }

    static void CALLBACK InterfaceChanged(void *context, MIB_IPINTERFACE_ROW *, MIB_NOTIFICATION_TYPE) {
        static_cast<NetworkSettings *>(context)->PublishReachability();
    }

    void PublishReachability() noexcept {
        try {
            std::lock_guard<std::mutex> delivery_lock(delegate_mutex_);
            if (!delegate_.on_reachability) return;
            std::pair<MIB_IPFORWARD_ROW2, MIB_IPFORWARD_ROW2> path;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                path = {Physical(AF_INET), Physical(AF_INET6)};
            }
            if (last_path_ && SamePhysicalRoute(last_path_->first, path.first) &&
                SamePhysicalRoute(last_path_->second, path.second)) return;
            last_path_ = path;
            partout_reachability info{};
            info.reachable = path.first.InterfaceLuid.Value || path.second.InterfaceLuid.Value;
            delegate_.on_reachability(delegate_.ctx, &info);
        } catch (...) {
            LogCurrentException("reachability notification");
        }
    }

    MIB_IPFORWARD_ROW2 Physical(ADDRESS_FAMILY family) {
        MIB_IPFORWARD_TABLE2 *table = nullptr;
        const auto status = api_.GetIpForwardTable2(family, &table);
        if (status == ERROR_NOT_FOUND || status == ERROR_NOT_SUPPORTED) return {};
        ThrowIfWindowsError(status);
        const std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(api_.FreeMibTable)> owned_table(table, api_.FreeMibTable);
        MIB_IPFORWARD_ROW2 best{};
        ULONG64 metric = std::numeric_limits<ULONG64>::max();
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto &route = table->Table[i];
            if (route.DestinationPrefix.PrefixLength != 0 || route.InterfaceLuid.Value == luid_.Value) continue;
            MIB_IF_ROW2 adapter{};
            adapter.InterfaceLuid = route.InterfaceLuid;
            if (api_.GetIfEntry2(&adapter) || adapter.OperStatus != IfOperStatusUp || adapter.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            MIB_IPINTERFACE_ROW ip{};
            InitializeIpInterfaceEntry(&ip);
            ip.Family = family;
            ip.InterfaceLuid = route.InterfaceLuid;
            if (api_.GetIpInterfaceEntry(&ip)) continue;
            const ULONG64 cost = static_cast<ULONG64>(route.Metric) + ip.Metric;
            if (cost < metric) {
                metric = cost;
                best = route;
            }
        }
        return best;
    }

    bool ClearUnlocked() noexcept {
        RestoreDNS();
        for (auto it = routes_.begin(); it != routes_.end();) {
            const auto status = api_.DeleteIpForwardEntry2(&*it);
            if (status && status != ERROR_NOT_FOUND) {
                pp_clog_v(PPLogLevelError, "Wintun route cleanup failed: %lu", status);
                ++it;
            } else {
                it = routes_.erase(it);
            }
        }
        for (auto it = addresses_.begin(); it != addresses_.end();) {
            const auto status = api_.DeleteUnicastIpAddressEntry(&*it);
            if (status && status != ERROR_NOT_FOUND) {
                pp_clog_v(PPLogLevelError, "Wintun address cleanup failed: %lu", status);
                ++it;
            } else {
                it = addresses_.erase(it);
            }
        }
        for (auto it = interfaces_.begin(); it != interfaces_.end();) {
            const auto status = api_.SetIpInterfaceEntry(&*it);
            if (status && status != ERROR_NOT_FOUND && status != ERROR_FILE_NOT_FOUND) {
                pp_clog_v(PPLogLevelError, "Wintun interface cleanup failed: %lu", status);
                ++it;
            } else {
                it = interfaces_.erase(it);
            }
        }
        const bool complete = !ipv4_dns_changed_ && !ipv6_dns_changed_ && routes_.empty() && addresses_.empty() && interfaces_.empty();
        if (complete) luid_ = {};
        return complete;
    }

    void RestoreDNS() noexcept {
        if (ipv6_dns_changed_) {
            // The controller exclusively owns a newly created Wintun adapter.
            // Its IPv6 static DNS list was empty before this transaction.
            DNS_INTERFACE_SETTINGS empty{};
            empty.Version = DNS_INTERFACE_SETTINGS_VERSION1;
            empty.Flags = DNS_SETTING_IPV6 | DNS_SETTING_NAMESERVER;
            wchar_t servers[] = L"";
            empty.NameServer = servers;
            const auto status = api_.SetInterfaceDnsSettings(guid_, &empty);
            if (status && status != ERROR_NOT_FOUND && status != ERROR_FILE_NOT_FOUND) {
                pp_clog_v(PPLogLevelError, "Wintun IPv6 DNS cleanup failed: %lu", status);
            } else {
                ipv6_dns_changed_ = false;
            }
        }
        if (ipv4_dns_changed_) {
            const auto status = api_.SetInterfaceDnsSettings(guid_, &previous_dns_);
            if (status && status != ERROR_NOT_FOUND && status != ERROR_FILE_NOT_FOUND) {
                pp_clog_v(PPLogLevelError, "Wintun DNS cleanup failed: %lu", status);
            } else {
                api_.FreeInterfaceDnsSettings(&previous_dns_);
                previous_dns_ = {};
                ipv4_dns_changed_ = false;
            }
        }
    }

    void AddRoute(IP_ADDRESS_PREFIX prefix, const std::optional<std::string> &gateway, bool bypass) {
        MIB_IPFORWARD_ROW2 row{};
        InitializeIpForwardEntry(&row);
        const auto family = prefix.Prefix.si_family;
        const auto &physical = family == AF_INET ? physical4_ : physical6_;
        if (bypass && !physical.InterfaceLuid.Value) throw std::system_error(std::make_error_code(std::errc::network_unreachable), "No physical route");
        row.InterfaceLuid = bypass ? physical.InterfaceLuid : luid_;
        row.DestinationPrefix = prefix;
        row.NextHop.si_family = family;
        if (gateway) row.NextHop = ParseIPAddress(*gateway, family);
        else if (bypass) row.NextHop = physical.NextHop;
        row.Metric = 0;
        row.Protocol = MIB_IPPROTO_NETMGMT;
        routes_.reserve(routes_.size() + 1);
        const auto status = api_.CreateIpForwardEntry2(&row);
        if (status == ERROR_OBJECT_ALREADY_EXISTS) return;
        ThrowIfWindowsError(status);
        routes_.push_back(row);
    }

    void ApplyIP(const Partout::Models::IPSettings &settings, ADDRESS_FAMILY family, ULONG mtu) {
        MIB_IPINTERFACE_ROW original{};
        InitializeIpInterfaceEntry(&original);
        original.InterfaceLuid = luid_;
        original.Family = family;
        ThrowIfWindowsError(api_.GetIpInterfaceEntry(&original));
        interfaces_.push_back(original);
        auto changed = original;
        changed.NlMtu = mtu;
        changed.UseAutomaticMetric = FALSE;
        changed.Metric = 1;
        changed.SitePrefixLength = 0;
        ThrowIfWindowsError(api_.SetIpInterfaceEntry(&changed));
        for (const auto &subnet : settings.subnets) {
            const auto prefix = ParseIPPrefix(subnet, family, false);
            MIB_UNICASTIPADDRESS_ROW row{};
            InitializeUnicastIpAddressEntry(&row);
            row.InterfaceLuid = luid_;
            row.Address = prefix.Prefix;
            row.OnLinkPrefixLength = prefix.PrefixLength;
            row.DadState = IpDadStatePreferred;
            addresses_.reserve(addresses_.size() + 1);
            const auto status = api_.CreateUnicastIpAddressEntry(&row);
            if (status == ERROR_OBJECT_ALREADY_EXISTS) continue;
            ThrowIfWindowsError(status);
            addresses_.push_back(row);
        }
        ApplyRoutes(settings, family);
    }

    void ApplyRoutes(const Partout::Models::IPSettings &settings, ADDRESS_FAMILY family) {
        std::vector<IP_ADDRESS_PREFIX> exclusions;
        for (const auto &route : settings.excludedRoutes) {
            const auto prefix = ParseIPPrefix(route.destination.value_or(family == AF_INET ? "0.0.0.0/0" : "::/0"), family, true);
            exclusions.push_back(prefix);
            AddRoute(prefix, route.gateway, true);
        }
        for (const auto &route : settings.includedRoutes) {
            const auto prefix = ParseIPPrefix(route.destination.value_or(family == AF_INET ? "0.0.0.0/0" : "::/0"), family, true);
            AddIncluded(prefix, route.gateway, exclusions);
        }
    }

    void AddIncluded(
        IP_ADDRESS_PREFIX prefix,
        const std::optional<std::string> &gateway,
        const std::vector<IP_ADDRESS_PREFIX> &exclusions
    ) {
        bool split = prefix.PrefixLength == 0;
        for (const auto &excluded : exclusions) {
            if (PrefixContains(excluded, prefix)) return;
            if (PrefixContains(prefix, excluded)) split = true;
        }
        if (!split) {
            AddRoute(prefix, gateway, false);
            return;
        }
        const unsigned bit = prefix.PrefixLength++;
        AddIncluded(prefix, gateway, exclusions);
        auto bytes = prefix.Prefix.si_family == AF_INET
                         ? reinterpret_cast<unsigned char *>(&prefix.Prefix.Ipv4.sin_addr)
                         : reinterpret_cast<unsigned char *>(&prefix.Prefix.Ipv6.sin6_addr);
        bytes[bit / 8] |= 1u << (7 - bit % 8);
        AddIncluded(prefix, gateway, exclusions);
    }

    struct Modules final {
        Partout::Models::IPModule ip;
        std::optional<Partout::Models::DNSModule> dns;
        std::optional<Partout::Models::HTTPProxyModule> http_proxy;
        std::optional<Partout::Models::OnDemandModule> on_demand;
    };

    Modules ResolveModules(const Partout::Models::TunnelRemoteInfoWrapper &info) const {
        Modules modules;
        modules.ip.mtu = 1420;
        auto read = [&](const Partout::Models::TaggedModule &entry) {
            if (const auto ip = std::get_if<Partout::Models::TaggedModuleIp>(&entry)) {
                if (ip->value.ipv4) modules.ip.ipv4 = ip->value.ipv4;
                if (ip->value.ipv6) modules.ip.ipv6 = ip->value.ipv6;
                if (ip->value.mtu && *ip->value.mtu) {
                    if (*ip->value.mtu < 68 || *ip->value.mtu > 65535) throw std::invalid_argument("Invalid MTU");
                    modules.ip.mtu = ip->value.mtu;
                }
            } else if (const auto item = std::get_if<Partout::Models::TaggedModuleDns>(&entry)) {
                modules.dns = item->value;
            } else if (const auto item = std::get_if<Partout::Models::TaggedModuleHTTPProxy>(&entry)) {
                modules.http_proxy = item->value;
            } else if (const auto item = std::get_if<Partout::Models::TaggedModuleOnDemand>(&entry)) {
                modules.on_demand = item->value;
            }
        };
        for (const auto &entry : info.profile.modules) {
            const auto id = std::visit([](const auto &item) -> std::string {
                if constexpr (std::is_same_v<std::decay_t<decltype(item)>, Partout::Models::TaggedModuleCustom>) {
                    return item.value.json.Value("id", std::string{});
                } else {
                    return item.value.id;
                }
            }, entry);
            if (std::find(info.profile.activeModulesIds.begin(), info.profile.activeModulesIds.end(), id) == info.profile.activeModulesIds.end()) continue;
            read(entry);
            if (id == info.originalModuleId && info.modules) {
                for (const auto &remote : *info.modules) read(remote);
            }
        }
        const bool has_ipv4 = modules.ip.ipv4 && !modules.ip.ipv4->subnets.empty();
        const bool has_ipv6 = modules.ip.ipv6 && !modules.ip.ipv6->subnets.empty();
        if (!has_ipv4 && !has_ipv6) throw std::invalid_argument("No tunnel addresses");
        if (modules.ip.ipv6 && modules.ip.mtu.value_or(1420) < 1280) throw std::invalid_argument("Invalid IPv6 MTU");
        if (modules.dns) {
            const bool cleartext = std::holds_alternative<Partout::Models::DNSModuleProtocolTypeCleartext>(modules.dns->protocolType);
            if (!cleartext || modules.dns->domainPolicy) {
                throw PartoutError({Models::PartoutErrorCode::requiredImplementation});
            }
        }
        return modules;
    }

    void Apply(const Partout::Models::TunnelRemoteInfoWrapper &info, NET_LUID adapter) {
        const auto modules = ResolveModules(info);
        if (!ClearUnlocked()) throw PartoutError({Models::PartoutErrorCode::ioFailure});
        luid_ = adapter;
        physical4_ = Physical(AF_INET);
        physical6_ = Physical(AF_INET6);
        ThrowIfWindowsError(api_.ConvertInterfaceLuidToGuid(&luid_, &guid_));
        try {
            if (info.address && *info.address != "127.0.0.1" && *info.address != "::1") {
                const auto family = info.address->find(':') == std::string::npos ? AF_INET : AF_INET6;
                AddRoute(ParseIPPrefix(*info.address, family, true), std::nullopt, true);
            }
            Apply(modules.ip);
            if (modules.dns) Apply(*modules.dns);
            if (modules.http_proxy) Apply(*modules.http_proxy);
            if (modules.on_demand) Apply(*modules.on_demand);
        } catch (...) {
            ClearUnlocked();
            throw;
        }
    }

    bool ConfigureSockets(const partout_socket_descriptor *sockets, size_t count) {
        if (!count) return true;
        if (count && !sockets) return false;
        const auto v4 = Physical(AF_INET);
        const auto v6 = Physical(AF_INET6);
        for (size_t i = 0; i < count; ++i) {
            WSAPROTOCOL_INFO protocol{};
            int length = sizeof(protocol);
            const SOCKET socket = static_cast<SOCKET>(sockets[i]);
            ThrowIfSocketError(api_.getsockopt(socket, SOL_SOCKET, SO_PROTOCOL_INFO, reinterpret_cast<char *>(&protocol), &length));
            if (protocol.iAddressFamily == AF_INET) {
                if (!v4.InterfaceIndex) return false;
                const DWORD index = htonl(v4.InterfaceIndex);
                ThrowIfSocketError(api_.setsockopt(socket, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char *>(&index), sizeof(index)));
            } else if (protocol.iAddressFamily == AF_INET6) {
                DWORD only = 1;
                length = sizeof(only);
                ThrowIfSocketError(api_.getsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<char *>(&only), &length));
                if (!v6.InterfaceIndex && (only || !v4.InterfaceIndex)) return false;
                if (v6.InterfaceIndex) {
                    const DWORD index = v6.InterfaceIndex;
                    ThrowIfSocketError(api_.setsockopt(socket, IPPROTO_IPV6, IPV6_UNICAST_IF, reinterpret_cast<const char *>(&index), sizeof(index)));
                }
                if (!only && v4.InterfaceIndex) {
                    const DWORD index = htonl(v4.InterfaceIndex);
                    ThrowIfSocketError(api_.setsockopt(socket, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char *>(&index), sizeof(index)));
                }
            } else {
                return false;
            }
        }
        return true;
    }

    void Apply(const Partout::Models::IPModule &module) {
        const auto mtu = static_cast<ULONG>(module.mtu.value_or(1420));
        if (module.ipv4) ApplyIP(*module.ipv4, AF_INET, mtu);
        if (module.ipv6) ApplyIP(*module.ipv6, AF_INET6, mtu);
    }

    void Apply(const Partout::Models::DNSModule &module) {
        if (module.servers.empty()) return;
        std::string servers;
        std::string servers6;
        for (const auto &server : module.servers) {
            const auto family = server.find(':') == std::string::npos ? AF_INET : AF_INET6;
            ParseIPAddress(server, family);
            if (module.routesThroughVPN)
                AddRoute(ParseIPPrefix(server, family, true), std::nullopt, !*module.routesThroughVPN);
            auto &list = family == AF_INET ? servers : servers6;
            if (!list.empty()) list += ',';
            list += server;
        }
        std::string searches;
        for (const auto &suffix : module.searchDomains.value_or(std::vector<std::string>{})) {
            if (!searches.empty()) searches += ',';
            searches += suffix;
        }
        auto server_text = UTF8ToWideString(servers);
        auto search_text = UTF8ToWideString(searches);
        auto domain_text = UTF8ToWideString(module.domainName.value_or(""));
        previous_dns_.Version = DNS_INTERFACE_SETTINGS_VERSION1;
        ThrowIfWindowsError(api_.GetInterfaceDnsSettings(guid_, &previous_dns_));
        previous_dns_.Flags = DNS_SETTING_NAMESERVER | DNS_SETTING_SEARCHLIST | DNS_SETTING_DOMAIN;
        ipv4_dns_changed_ = true;
        DNS_INTERFACE_SETTINGS settings{};
        settings.Version = DNS_INTERFACE_SETTINGS_VERSION1;
        settings.Flags = DNS_SETTING_NAMESERVER | DNS_SETTING_SEARCHLIST | DNS_SETTING_DOMAIN;
        settings.NameServer = server_text.data();
        settings.SearchList = search_text.data();
        settings.Domain = domain_text.data();
        ThrowIfWindowsError(api_.SetInterfaceDnsSettings(guid_, &settings));
        if (!servers6.empty()) {
            auto server_text6 = UTF8ToWideString(servers6);
            DNS_INTERFACE_SETTINGS settings6{};
            settings6.Version = DNS_INTERFACE_SETTINGS_VERSION1;
            settings6.Flags = DNS_SETTING_IPV6 | DNS_SETTING_NAMESERVER;
            settings6.NameServer = server_text6.data();
            ipv6_dns_changed_ = true;
            ThrowIfWindowsError(api_.SetInterfaceDnsSettings(guid_, &settings6));
        }
    }

    void Apply(const Partout::Models::HTTPProxyModule &) {
        pp_clog(PPLogLevelNotice, "Wintun HTTPProxy is unimplemented");
    }

    void Apply(const Partout::Models::OnDemandModule &) {
        pp_clog(PPLogLevelNotice, "Wintun OnDemand is unimplemented");
    }
};
}

extern "C" void *NetworkSettingsCreate(void) {
    try {
        return new Partout::Wintun::NetworkSettings;
    } catch (...) {
        LogCurrentException("creation");
        return nullptr;
    }
}

extern "C" void NetworkSettingsDestroy(void *context) {
    delete static_cast<Partout::Wintun::NetworkSettings *>(context);
}

extern "C" void NetworkSettingsSetDelegate(void *context, const partout_controller_delegate *delegate) {
    if (!context) return;
    try {
        static_cast<Partout::Wintun::NetworkSettings *>(context)->SetDelegate(delegate);
    } catch (...) {
        LogCurrentException("reachability monitoring");
    }
}

extern "C" void NetworkSettingsClear(void *context) {
    if (!context) return;
    try {
        auto &settings = *static_cast<Partout::Wintun::NetworkSettings *>(context);
        settings.Clear();
    } catch (...) {
        LogCurrentException("cleanup");
    }
}

extern "C" bool NetworkSettingsApply(void *context, NET_LUID luid, const char *json) {
    if (!context || !json) return false;
    try {
        auto &settings = *static_cast<Partout::Wintun::NetworkSettings *>(context);
        settings.Apply(luid, json);
        return true;

    } catch (...) {
        LogCurrentException("settings");
        return false;
    }
}

extern "C" bool NetworkSettingsConfigureSockets(void *context, const partout_socket_descriptor *sockets, size_t count) {
    if (!context) return false;
    try {
        auto &settings = *static_cast<Partout::Wintun::NetworkSettings *>(context);
        return settings.Configure(sockets, count);
    } catch (...) {
        LogCurrentException("socket configuration");
        return false;
    }
}

extern "C" bool NetworkSettingsReachable(void *context) {
    if (!context) return false;
    try {
        auto &settings = *static_cast<Partout::Wintun::NetworkSettings *>(context);
        return settings.Reachable();
    } catch (...) {
        LogCurrentException("reachability");
        return false;
    }
}

void *Partout::Wintun::NetworkSettingsCreateWithAPI(const NetworkSettingsAPI &api) {
    return new NetworkSettings(api);
}

namespace {
void ThrowIfWindowsError(ULONG status) {
    if (status != NO_ERROR) throw std::system_error(static_cast<int>(status), std::system_category(), "Windows network error");
}

bool SamePhysicalRoute(const MIB_IPFORWARD_ROW2 &left, const MIB_IPFORWARD_ROW2 &right) {
    if (left.InterfaceLuid.Value != right.InterfaceLuid.Value) return false;
    if (!left.InterfaceLuid.Value) return true;
    if (left.NextHop.si_family != right.NextHop.si_family) return false;
    if (left.NextHop.si_family == AF_INET) {
        return left.NextHop.Ipv4.sin_addr.s_addr == right.NextHop.Ipv4.sin_addr.s_addr;
    }
    return left.NextHop.Ipv6.sin6_scope_id == right.NextHop.Ipv6.sin6_scope_id &&
           std::memcmp(&left.NextHop.Ipv6.sin6_addr, &right.NextHop.Ipv6.sin6_addr, sizeof(IN6_ADDR)) == 0;
}

void ThrowIfSocketError(int result) {
    if (result == SOCKET_ERROR) {
        throw std::system_error(WSAGetLastError(), std::system_category(), "Socket configuration");
    }
}

SOCKADDR_INET ParseIPAddress(const std::string &text, ADDRESS_FAMILY family) {
    SOCKADDR_INET result{};
    result.si_family = family;
    void *bytes = family == AF_INET ? static_cast<void *>(&result.Ipv4.sin_addr) : &result.Ipv6.sin6_addr;
    if (InetPtonA(family, text.c_str(), bytes) != 1) throw std::invalid_argument("Invalid IP address");
    return result;
}

IP_ADDRESS_PREFIX ParseIPPrefix(const std::string &text, ADDRESS_FAMILY family, bool network) {
    const auto slash = text.find('/');
    IP_ADDRESS_PREFIX result{};
    result.Prefix = ParseIPAddress(text.substr(0, slash), family);
    unsigned length = family == AF_INET ? 32 : 128;
    if (slash != std::string::npos) {
        const auto first = text.data() + slash + 1;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(first, end, length);
        if (parsed.ec != std::errc{} || parsed.ptr != end || length > (family == AF_INET ? 32u : 128u))
            throw std::invalid_argument("Invalid prefix");
    }
    result.PrefixLength = static_cast<UINT8>(length);
    if (network) {
        auto bytes = family == AF_INET ? reinterpret_cast<unsigned char *>(&result.Prefix.Ipv4.sin_addr)
                                      : reinterpret_cast<unsigned char *>(&result.Prefix.Ipv6.sin6_addr);
        const unsigned size = family == AF_INET ? 4 : 16;
        for (unsigned bit = length; bit < size * 8; ++bit) bytes[bit / 8] &= ~(1u << (7 - bit % 8));
    }
    return result;
}

std::wstring UTF8ToWideString(const std::string &text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
    if (!size) throw std::invalid_argument("Invalid UTF-8");
    std::wstring result(size, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, result.data(), size))
        throw std::invalid_argument("Invalid UTF-8");
    result.pop_back();
    return result;
}

const unsigned char *IPAddressBytes(const SOCKADDR_INET &address) {
    return address.si_family == AF_INET ? reinterpret_cast<const unsigned char *>(&address.Ipv4.sin_addr)
                                      : reinterpret_cast<const unsigned char *>(&address.Ipv6.sin6_addr);
}

bool PrefixContains(const IP_ADDRESS_PREFIX &outer, const IP_ADDRESS_PREFIX &inner) {
    if (outer.Prefix.si_family != inner.Prefix.si_family || outer.PrefixLength > inner.PrefixLength) return false;
    for (unsigned bit = 0; bit < outer.PrefixLength; ++bit) {
        const auto mask = 1u << (7 - bit % 8);
        if ((IPAddressBytes(outer.Prefix)[bit / 8] & mask) != (IPAddressBytes(inner.Prefix)[bit / 8] & mask)) return false;
    }
    return true;
}
}

namespace {
void LogCurrentException(const char *operation) noexcept {
    try {
        const auto error = Partout::PartoutError::FromCurrentException();
        pp_clog_v(PPLogLevelError, "Wintun %s failed: %s", operation, error.Code().ToString().c_str());
        if (error.reason) {
            try {
                std::rethrow_exception(error.reason);
            } catch (const std::system_error &cause) {
                pp_clog_v(PPLogLevelError, "Wintun cause (%d): %s", cause.code().value(), cause.what());
            } catch (const std::exception &cause) {
                pp_clog_v(PPLogLevelError, "Wintun cause: %s", cause.what());
            } catch (...) {}
        }
    } catch (...) {
        // Normalization may allocate; no exception may cross the C ABI.
        pp_clog(PPLogLevelError, "Wintun error reporting failed");
    }
}
}
