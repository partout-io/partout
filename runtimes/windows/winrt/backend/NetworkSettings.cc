// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include <ws2tcpip.h>
#include "NetworkSettings.h"
#include "NetworkMonitor.h"
#include "../../SocketPolicy.h"
#include <partout/shared/Log.h>
#include <partout/shared/ProfileExtensions.h>
#include <charconv>
#include <stdexcept>
#include <string>
#include <system_error>

namespace {
bool MatchesSuffix(const std::string &name, const std::string &suffix) {
    if (suffix.empty() || suffix == "." || name == suffix) return true;
    if (name.size() <= suffix.size()) return false;
    const auto offset = name.size() - suffix.size();
    return (suffix.front() == '.' || name[offset - 1] == '.') && name.compare(offset, suffix.size(), suffix) == 0;
}

void CheckInterface(SOCKET socket, int level, int option, DWORD expected) {
    const auto name = level == IPPROTO_IP ? "IP_UNICAST_IF" : "IPV6_UNICAST_IF";
    // Both getters return host order, including IPv4 whose setter takes network order.
    DWORD actual = 0;
    int length = sizeof(actual);
    if (getsockopt(socket, level, option, reinterpret_cast<char *>(&actual), &length) == SOCKET_ERROR) {
        Partout::Log::AppendError(
            "Partout::ConfigureSockets: socket=%zu getsockopt(%s) failed: Winsock=%d",
            socket, name, WSAGetLastError()
        );
        return;
    }
    if (length != sizeof(actual) || actual != expected) {
        Partout::Log::AppendError(
            "Partout::ConfigureSockets: socket=%zu %s mismatch: expected=%lu actual=%lu length=%d",
            socket, name, expected, actual, length
        );
        return;
    }
    Partout::Log::AppendDebug(
        "Partout::ConfigureSockets: socket=%zu %s verified: expected=%lu actual=%lu",
        socket, name, expected, actual
    );
}
} // namespace

using namespace winrt;
using namespace winrt::Windows::Networking;
using namespace winrt::Windows::Networking::Vpn;

namespace Partout::WinRT {

NetworkSettings::NetworkSettings(const char *json, Models::TunnelControllerOptions controller_options) {
    if (!json) throw hresult_invalid_argument(L"Missing negotiated tunnel settings");
    std::vector<std::string> endpoints;
    try {
        auto info = Models::TunnelRemoteInfoWrapper::FromJson(Json::Parse(json));
        if (info.endpointHostnames) endpoints = std::move(*info.endpointHostnames);
        const auto apply = [&](const Models::TaggedModule &entry) {
            if (const auto *ip = std::get_if<Models::TaggedModuleIp>(&entry))
                ApplyIP(ip->value);
            else if (const auto *dns = std::get_if<Models::TaggedModuleDns>(&entry))
                ApplyDNS(dns->value);
        };
        Profile::ForEachTunnelModule(info, apply);
    } catch (const Json::Error &) {
        throw hresult_invalid_argument(L"Invalid negotiated tunnel settings");
    } catch (const std::logic_error &) {
        throw hresult_invalid_argument(L"Invalid negotiated tunnel settings");
    }
    if (domains_.DomainNameList().Size() == 0 && !controller_options.dnsFallbackServers.empty()) {
        Models::DNSModule fallback{};
        fallback.protocolType = Models::DNSModuleProtocolTypeCleartext{};
        fallback.servers = controller_options.dnsFallbackServers;
        ApplyDNS(fallback);
    }
    // Let Windows resolve the VPN's own hosts while the tunnel is reconnecting.
    const auto domains = domains_.DomainNameList();
    const auto suffix_count = domains.Size();
    for (const auto &endpoint : endpoints) {
        HostName host{nullptr};
        try {
            host = HostName{to_hstring(endpoint)};
        } catch (const hresult_invalid_argument &) {
            Log::AppendNotice("Partout: skipping invalid VPN endpoint hostname: %s", Log::Sensitive(endpoint.c_str()));
            continue;
        }
        if (host.Type() != HostNameType::DomainName) continue;
        const auto name = to_string(host.CanonicalName());
        for (uint32_t i = 0; i < suffix_count; ++i) {
            const auto suffix = domains.GetAt(i).DomainName();
            if (suffix && !MatchesSuffix(name, to_string(suffix.CanonicalName()))) continue;
            domains.Append(VpnDomainNameInfo{to_hstring(name), VpnDomainNameType::FullyQualified, nullptr, nullptr});
            Log::AppendDebug("Partout: VPN endpoint DNS exemption: %s", Log::Sensitive(name.c_str()));
            break;
        }
    }
    Validate();
}

uint32_t NetworkSettings::MaxFrame() const {
    return mtu_ + encapsulation_headroom;
}

void NetworkSettings::ApplyIP(const Models::IPModule &settings) {
    if (settings.ipv4) ApplyAddresses(*settings.ipv4, HostNameType::Ipv4);
    if (settings.ipv6) ApplyAddresses(*settings.ipv6, HostNameType::Ipv6);
    if (settings.mtu) ApplyMTU(*settings.mtu);
}

void NetworkSettings::ApplyAddresses(const Models::IPSettings &settings, HostNameType family) {
    const bool v4 = family == HostNameType::Ipv4;
    const auto &addresses = v4 ? ipv4_ : ipv6_;
    for (const auto &subnet : settings.subnets)
        addresses.Append(ParseSubnet(to_hstring(subnet), family, false).Address());

    if (v4) {
        routes_.Ipv4InclusionRoutes(
            ReadRoutes(settings.includedRoutes, routes_.Ipv4InclusionRoutes(), family, true));
        routes_.Ipv4ExclusionRoutes(
            ReadRoutes(settings.excludedRoutes, routes_.Ipv4ExclusionRoutes(), family, false));
    } else {
        routes_.Ipv6InclusionRoutes(
            ReadRoutes(settings.includedRoutes, routes_.Ipv6InclusionRoutes(), family, true));
        routes_.Ipv6ExclusionRoutes(
            ReadRoutes(settings.excludedRoutes, routes_.Ipv6ExclusionRoutes(), family, false));
    }
}

void NetworkSettings::ApplyDNS(const Models::DNSModule &settings) {
    if (!std::holds_alternative<Models::DNSModuleProtocolTypeCleartext>(settings.protocolType))
        throw hresult_not_implemented(
            L"Encrypted DNS is not supported by the VPN channel settings");

    const auto servers = single_threaded_vector<HostName>();
    for (const auto &server : settings.servers) {
        const HostName host{to_hstring(server)};
        if (host.Type() != HostNameType::Ipv4 && host.Type() != HostNameType::Ipv6)
            throw hresult_invalid_argument(L"DNS servers must be IP addresses");
        servers.Append(host);
    }
    const auto domains = domains_.DomainNameList();
    domains.Clear();
    if (servers.Size() == 0) return;

    const auto names = settings.searchDomains.value_or(std::vector<std::string>{});
    const auto policy = settings.domainPolicy
                            ? settings.domainPolicy->value
                            : Models::DNSModuleDomainPolicy::INVALID_VALUE_OPENAPI_GENERATED;
    const bool match = policy == Models::DNSModuleDomainPolicy::match ||
                       policy == Models::DNSModuleDomainPolicy::matchAndSearch;
    const auto proxies = single_threaded_vector<HostName>();
    if (match && !names.empty()) {
        for (const auto &name : names)
            domains.Append(
                VpnDomainNameInfo{to_hstring(name), VpnDomainNameType::Suffix, servers, proxies});
    } else {
        domains.Append(VpnDomainNameInfo{L".", VpnDomainNameType::Suffix, servers, proxies});
    }
    if (settings.domainName)
        domains.Append(VpnDomainNameInfo{to_hstring(*settings.domainName),
                                         VpnDomainNameType::Suffix, servers, proxies});
    if (!names.empty() && policy != Models::DNSModuleDomainPolicy::match)
        Log::AppendNotice(
            "Partout::NetworkSettings: DNS search suffixes unsupported; DNS resolution rules applied"
        );
}

void NetworkSettings::ApplyMTU(int32_t mtu) {
    // Zero requests the platform default, preserving any earlier explicit MTU.
    if (mtu == 0) return;
    if (mtu < 68 || mtu > static_cast<int32_t>(65535 - encapsulation_headroom))
        throw hresult_invalid_argument(L"Invalid negotiated MTU");
    mtu_ = static_cast<uint32_t>(mtu);
}

void NetworkSettings::Validate() const {
    if (ipv4_.Size() == 0 && ipv6_.Size() == 0)
        throw hresult_invalid_argument(L"No negotiated tunnel addresses");
    if (ipv6_.Size() && mtu_ < 1280)
        throw hresult_invalid_argument(L"IPv6 requires an MTU of at least 1280");
}

NetworkSettings::HostName NetworkSettings::ParseAddress(const hstring &text, HostNameType family) {
    const HostName host{text};
    if (host.Type() != family)
        throw hresult_invalid_argument(L"Tunnel address has the wrong IP family");
    return host;
}

NetworkSettings::VpnRoute NetworkSettings::ParseSubnet(
    const hstring &text,
    HostNameType family,
    bool network
) {
    auto raw = to_string(text);
    const auto slash = raw.find('/');
    const uint32_t bits = family == HostNameType::Ipv4 ? 32 : 128;
    uint32_t prefix = bits;
    if (slash != std::string::npos) {
        const auto end = raw.data() + raw.size();
        const auto parsed = std::from_chars(raw.data() + slash + 1, end, prefix);
        if (parsed.ec != std::errc{} || parsed.ptr != end || prefix > bits)
            throw hresult_invalid_argument(L"Invalid tunnel prefix length");
        raw.resize(slash);
    }
    const auto host = ParseAddress(to_hstring(raw), family);
    if (!network) return VpnRoute{host, static_cast<uint8_t>(prefix)};

    const int af = family == HostNameType::Ipv4 ? AF_INET : AF_INET6;
    uint8_t bytes[16]{};
    if (InetPtonW(af, host.CanonicalName().c_str(), bytes) != 1) throw hresult_invalid_argument();
    for (uint32_t bit = prefix; bit < bits; ++bit)
        bytes[bit / 8] &= static_cast<uint8_t>(~(0x80u >> (bit % 8)));
    wchar_t address[INET6_ADDRSTRLEN]{};
    if (!InetNtopW(af, bytes, address, INET6_ADDRSTRLEN)) throw hresult_invalid_argument();
    return VpnRoute{HostName{address}, static_cast<uint8_t>(prefix)};
}

NetworkSettings::RouteList NetworkSettings::ReadRoutes(
    const std::vector<Models::Route> &settings,
    RouteList routes,
    HostNameType family,
    bool included
) {
    if (!routes) routes = single_threaded_vector<VpnRoute>();
    const bool v4 = family == HostNameType::Ipv4;
    for (const auto &route : settings) {
        // Windows routes select an interface, not a per-route gateway.
        if (route.gateway) ParseAddress(to_hstring(*route.gateway), family);
        const auto destination =
            ParseSubnet(route.destination ? to_hstring(*route.destination)
                                          : hstring{v4 ? L"0.0.0.0/0" : L"::/0"},
                        family, true);
        if (!included || destination.PrefixSize() != 0) {
            routes.Append(destination);
            continue;
        }
        // With additional inclusion routes, WinRT can leave the physical /0 at a lower
        // metric than the VPN /0. Two /1 routes take precedence by prefix length.
        routes.Append(ParseSubnet(v4 ? L"0.0.0.0/1" : L"::/1", family, true));
        routes.Append(ParseSubnet(v4 ? L"128.0.0.0/1" : L"8000::/1", family, true));
    }
    return routes;
}

bool ConfigureSockets(
    void *ctx,
    const partout_reachability *reachability,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept {
    try {
        Log::AppendDebug("Partout::ConfigureSockets: session=%p count=%zu", ctx, count);
        if (!count) return true;
        if (!sockets) {
            Log::AppendError("Partout::ConfigureSockets: missing descriptors");
            return false;
        }
        if (!reachability || !reachability->reachable || !reachability->interface_index) {
            Log::AppendError("Partout::ConfigureSockets: missing reachable interface");
            return false;
        }
        const auto index = reachability->interface_index;
        uint32_t ipv4, ipv6;
        if (!NetworkMonitor::InterfaceFamilies(index, &ipv4, &ipv6)) {
            Log::AppendError("Partout::ConfigureSockets: interface %u unavailable", index);
            return false;
        }
        Log::AppendDebug("Partout::ConfigureSockets: IPv4 index=%u, IPv6 index=%u", ipv4, ipv6);
        Winsock::API api;
        api.check_interface = CheckInterface;
        if (!Winsock::ConfigureSockets(sockets, count, ipv4, ipv6, api)) {
            Log::AppendError("Partout::ConfigureSockets: no matching interface for socket family");
            return false;
        }
        return true;
    } catch (const std::system_error &error) {
        Log::AppendError("Partout::ConfigureSockets: Winsock=%d", error.code().value());
        return false;
    } catch (...) {
        Log::AppendError("Partout::ConfigureSockets: HRESULT=0x%08x",
            static_cast<unsigned>(winrt::to_hresult().value)
        );
        return false;
    }
}

} // namespace Partout::WinRT
