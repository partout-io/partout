// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <ws2tcpip.h>
#include "Helpers.h"
#include <appmodel.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <roapi.h>
#include <limits>
#include <partout/shared/PartoutError.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>

namespace {
constexpr wchar_t RootElementName[] = L"PartoutProfile";
constexpr wchar_t IdFieldName[] = L"id";
namespace Xml = winrt::Windows::Data::Xml::Dom;
} // namespace

namespace Partout::WinRT {
void Apartment::EnsureMultithreaded() {
    // Activation factories on daemon and Go threads outlive individual sessions.
    static const auto apartment = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        winrt::check_hresult(CoIncrementMTAUsage(&cookie));
        return cookie;
    }();
    (void)apartment;
}

Apartment::Apartment(bool allow_sta) {
    EnsureMultithreaded();
    const auto hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (allow_sta && hr == RPC_E_CHANGED_MODE) return;
    winrt::check_hresult(hr);
    initialized_ = true;
}

Apartment::~Apartment() {
    if (initialized_) RoUninitialize();
}

winrt::hstring PackageFamily() {
    wchar_t buffer[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = ARRAYSIZE(buffer);
    winrt::check_win32(GetCurrentPackageFamilyName(&length, buffer));
    return winrt::hstring(buffer);
}

std::optional<Partout::Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const winrt::hstring &name) {
    MIB_IF_ROW2 row{};
    if (ConvertInterfaceAliasToLuid(name.c_str(), &row.InterfaceLuid) != NO_ERROR || GetIfEntry2(&row) != NO_ERROR) return {};
    if (row.OperStatus != IfOperStatusUp || (row.Type != IF_TYPE_PPP && row.Type != IF_TYPE_TUNNEL)) return {};
    constexpr auto limit = static_cast<ULONG64>(std::numeric_limits<int64_t>::max());
    if (row.InOctets > limit || row.OutOctets > limit) return {};
    Partout::Models::TunnelSnapshotEnvironment result{};
    result.connectionStatus.value = Partout::Models::ConnectionStatus::connected;
    result.dataCount.sent = static_cast<int64_t>(row.OutOctets);
    result.dataCount.received = static_cast<int64_t>(row.InOctets);
    return result;
}

Models::TunnelStatus::eTunnelStatus DecodeVpnStatus(winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus status) {
    using Status = winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus;
    using Value = Models::TunnelStatus;
    switch (status) {
        case Status::Disconnected: return Value::inactive;
        case Status::Disconnecting: return Value::deactivating;
        case Status::Connecting: return Value::activating;
        case Status::Connected: return Value::active;
        default: throw PartoutError({Models::PartoutErrorCode::decoding});
    }
}

namespace Coder {
winrt::hstring EncodeId(const std::string &id) {
    const Xml::XmlDocument xml;
    const auto element = xml.CreateElement(RootElementName);
    element.SetAttribute(IdFieldName, winrt::to_hstring(id));
    xml.AppendChild(element);
    return xml.GetXml();
}

std::optional<std::string> DecodeId(const winrt::hstring &configuration) try {
    if (configuration.empty() || configuration.size() > 1024 * 1024) return {};
    const Xml::XmlLoadSettings options;
    options.ProhibitDtd(true);
    options.ResolveExternals(false);
    options.MaxElementDepth(8);
    const Xml::XmlDocument xml;
    xml.LoadXml(configuration, options);
    const auto element = xml.DocumentElement();
    if (!element || element.TagName() != RootElementName) return {};
    auto id = winrt::to_string(element.GetAttribute(IdFieldName));
    if (id.find_first_not_of(" \t\r\n") == std::string::npos) return {};
    return id;
} catch (const winrt::hresult_error &) {
    return {};
}
} // namespace Coder
} // namespace Partout::WinRT
