// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/ProfileConfiguration.h>
#include <winrt/Windows.Data.Xml.Dom.h>

namespace Partout::WinRT::ProfileConfiguration {
namespace Xml = winrt::Windows::Data::Xml::Dom;

winrt::hstring EncodeId(const std::string &id) {
    const Xml::XmlDocument xml;
    const auto element = xml.CreateElement(L"PartoutProfile");
    element.SetAttribute(L"id", winrt::to_hstring(id));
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
    if (!element || element.TagName() != L"PartoutProfile") return {};
    const auto id = winrt::to_string(element.GetAttribute(L"id"));
    if (id.find_first_not_of(" \t\r\n") == std::string::npos) return {};
    return id;
} catch (const winrt::hresult_error &) {
    return {};
}
}
