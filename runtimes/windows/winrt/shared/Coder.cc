// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "Coder.h"
#include <partout/shared/PartoutError.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>

namespace {
constexpr wchar_t RootElementName[] = L"PartoutProfile";
constexpr wchar_t IdFieldName[] = L"id";
namespace Xml = winrt::Windows::Data::Xml::Dom;
} // namespace

namespace Partout::WinRT::Coder {
Models::TunnelStatus::eTunnelStatus DecodeStatus(winrt::Windows::Networking::Vpn::VpnManagementConnectionStatus status) {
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
} // namespace Partout::WinRT::Coder
