// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <partout/winrt/WinRTTunnelStrategy.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/TunnelSnapshot.h>
#include "backend/Log.h"
#include <appmodel.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <winrt/Windows.Security.Credentials.h>
#include <chrono>
#include <stdexcept>
#include <system_error>
#include <partout/PartoutError.h>
#include <sstream>
#include <iomanip>
#include <limits>
#include <thread>

namespace {
thread_local const std::atomic_bool *cancellation = nullptr;
struct Apartment {
    Apartment() {
        // WinRT activation factories are cached across workers. Keep their MTA
        // alive for the process lifetime, including after a worker has exited.
        static const auto process_apartment = [] {
            CO_MTA_USAGE_COOKIE cookie{};
            winrt::check_hresult(CoIncrementMTAUsage(&cookie));
            return cookie;
        }();
        (void)process_apartment;
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    }

    ~Apartment() {
        winrt::uninit_apartment();
    }
};

std::system_error WindowsError(const char *operation, winrt::hresult code) {
    std::ostringstream message;
    message << operation << " failed (HRESULT=0x" << std::hex << std::uppercase
            << std::setw(8) << std::setfill('0') << static_cast<unsigned>(code.value) << ").";
    if (code == E_ACCESSDENIED) return std::system_error(std::make_error_code(std::errc::permission_denied));
    if (code == E_ABORT || code == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return std::system_error(std::make_error_code(std::errc::operation_canceled));
    if (code == HRESULT_FROM_WIN32(ERROR_TIMEOUT))
        return std::system_error(std::make_error_code(std::errc::timed_out));
    return std::system_error(code.value, std::system_category(), message.str());
}

template<typename Operation>
auto Await(const char *name, const Operation &operation,
           std::chrono::seconds timeout = Partout::WinRTTunnelStrategy::ManagementOperationTimeout
) {
    try {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (operation.Status() == winrt::Windows::Foundation::AsyncStatus::Started) {
            if ((cancellation && cancellation->load()) || std::chrono::steady_clock::now() >= deadline) {
                operation.Cancel();
                throw Partout::PartoutError({cancellation && cancellation->load()
                    ? Partout::Models::PartoutErrorCode::operationCancelled
                    : Partout::Models::PartoutErrorCode::timeout});
            }
            std::this_thread::sleep_for(Partout::WinRTTunnelStrategy::AsyncPollInterval);
        }
        return operation.get();
    } catch (const winrt::hresult_error &error) {
        throw WindowsError(name, error.code());
    }
}

void Check(const char *operation, winrt::Windows::Networking::Vpn::VpnManagementErrorStatus status) {
    using Status = winrt::Windows::Networking::Vpn::VpnManagementErrorStatus;
    if (status == Status::AccessDenied) throw std::system_error(std::make_error_code(std::errc::permission_denied));
    if (status == Status::GeneralAuthenticationFailure || status == Status::UserNamePassword)
        throw Partout::PartoutError({Partout::Models::PartoutErrorCode::authentication});
    if (status == Status::DnsNotResolvable)
        throw Partout::PartoutError({Partout::Models::PartoutErrorCode::dnsFailure});
    if (status != Status::Ok)
        throw std::runtime_error(std::string(operation) + " rejected (VpnManagementErrorStatus=" +
                                 std::to_string(static_cast<int>(status)) + ").");
}

winrt::hstring Family() {
    UINT32 length = 0;
    auto result = GetCurrentPackageFamilyName(&length, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER)
        throw std::runtime_error("Package identity unavailable (Win32 " + std::to_string(result) + ").");
    std::wstring family(length, L'\0');
    result = GetCurrentPackageFamilyName(&length, family.data());
    if (result != ERROR_SUCCESS)
        throw std::runtime_error("Unable to read package identity (Win32 " + std::to_string(result) + ").");
    family.resize(length - 1);
    return winrt::hstring(family);
}

struct OwnedProfile {
    winrt::Windows::Networking::Vpn::VpnPlugInProfile profile;
    std::string id;
};

std::vector<OwnedProfile> OwnedProfiles(const winrt::Windows::Networking::Vpn::VpnManagementAgent &agent) {
    const auto family = Family();
    std::vector<OwnedProfile> result;
    for (const auto &item : Await("Enumerate VPN profiles", agent.GetProfilesAsync())) {
        const auto profile = item.try_as<winrt::Windows::Networking::Vpn::VpnPlugInProfile>();
        if (!profile || profile.VpnPluginPackageFamilyName() != family) continue;
        if (const auto id = Partout::WinRTTunnelStrategy::DecodeId(profile.CustomConfiguration())) result.push_back({profile, *id});
    }
    return result;
}

winrt::Windows::Networking::Vpn::VpnPlugInProfile Find(const winrt::Windows::Networking::Vpn::VpnManagementAgent &agent, const std::string &id) {
    for (const auto &profile : OwnedProfiles(agent)) {
        if (profile.id == id) return profile.profile;
    }
    return nullptr;
}

std::optional<Partout::Models::TunnelSnapshotEnvironment> Environment(const winrt::Windows::Networking::Vpn::VpnPlugInProfile &profile) {
    // VpnManagementAgent has no counters. Resolve only this VPN's interface;
    // never substitute physical-adapter or machine-wide traffic.
    MIB_IF_ROW2 row{};
    if (ConvertInterfaceAliasToLuid(profile.ProfileName().c_str(), &row.InterfaceLuid) != NO_ERROR ||
        GetIfEntry2(&row) != NO_ERROR) return std::nullopt;
    return Partout::WinRTTunnelStrategy::InterfaceEnvironment(row);
}

template<typename Action>
auto WithAgent(const std::atomic_bool &canceled, const char *operation, Action action) {
    try {
        if (canceled.load()) throw Partout::PartoutError({Partout::Models::PartoutErrorCode::operationCancelled});
        Apartment apartment;
        struct CancellationScope {
            const std::atomic_bool *previous = cancellation;
            ~CancellationScope() {
                cancellation = previous;
            }
        } scope;
        cancellation = &canceled;
        return action(winrt::Windows::Networking::Vpn::VpnManagementAgent{});
    } catch (const winrt::hresult_error &error) {
        // WinRT messages can echo custom configuration. Report only stage/code.
        throw WindowsError(operation, error.code());
    }
}
} // namespace

using namespace winrt::Windows::Networking::Vpn;
using namespace winrt::Windows::Foundation;

namespace Partout {
bool WinRTTunnelStrategy::NamesEqual(const winrt::hstring &left, const winrt::hstring &right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<std::string> WinRTTunnelStrategy::DecodeId(const winrt::hstring &xml) {
    // The display name is editable and is never the profile identity.
    try {
        if (xml.empty() || xml.size() > 1024 * 1024) return std::nullopt;
        using namespace winrt::Windows::Data::Xml::Dom;
        const XmlLoadSettings settings;
        settings.ProhibitDtd(true);
        settings.ResolveExternals(false);
        settings.MaxElementDepth(8);
        const XmlDocument document;
        document.LoadXml(xml, settings);
        const auto root = document.DocumentElement();
        if (!root || root.TagName() != L"PartoutProfile" || root.GetAttribute(L"version") != L"1")
            return std::nullopt;
        std::wstring json;
        bool has_connection_details = false;
        for (const auto &node : root.ChildNodes()) {
            if (node.NodeType() == NodeType::TextNode || node.NodeType() == NodeType::DataSectionNode) {
                json += node.InnerText();
            } else if (node.NodeType() == NodeType::ElementNode &&
                       node.NodeName() == L"ConnectionDetails" && !has_connection_details) {
                has_connection_details = true;
            } else {
                return std::nullopt;
            }
        }
        const auto decoded = Models::TaggedProfile::FromJson(Json::Parse(winrt::to_string(json)));
        if (decoded.id.empty()) return std::nullopt;
        return decoded.id;
    } catch (...) {
        // Unrecognized configuration is not ours to modify. Never log payloads.
        return std::nullopt;
    }
}

std::optional<Models::TunnelSnapshotEnvironment> WinRTTunnelStrategy::InterfaceEnvironment(const MIB_IF_ROW2 &row) {
    if (row.OperStatus != IfOperStatusUp || (row.Type != IF_TYPE_PPP && row.Type != IF_TYPE_TUNNEL))
        return std::nullopt;
    const auto maximum = static_cast<ULONG64>(std::numeric_limits<int64_t>::max());
    if (row.InOctets > maximum || row.OutOctets > maximum) return std::nullopt;
    Models::TunnelSnapshotEnvironment environment{};
    environment.connectionStatus.value = Models::ConnectionStatus::connected;
    environment.dataCount.received = static_cast<int64_t>(row.InOctets);
    environment.dataCount.sent = static_cast<int64_t>(row.OutOctets);
    return environment;
}

std::optional<VpnManagementConnectionStatus> WinRTTunnelStrategy::ReadConnectionStatus(
    const std::function<VpnManagementConnectionStatus()> &read, std::string &error
) {
    error.clear();
    try {
        return read();
    } catch (const winrt::hresult_error &failure) {
        error = WindowsError("Read VPN profile status", failure.code()).what();
        return std::nullopt;
    }
}

WinRTTunnelStrategy::WinRTTunnelStrategy(const std::string &server_uri) : server_uri_(server_uri) {
    if (server_uri_.empty()) throw std::invalid_argument("The server URI is empty.");
    Log::Write(PartoutLogLevelInfo, "Partout::Tunnel initialized\n");
}

WinRTTunnelStrategy::~WinRTTunnelStrategy() = default;

std::vector<Models::TunnelSnapshot> WinRTTunnelStrategy::Fetch() {
    return WithAgent(canceled_, "Fetch profiles", [&](const auto &agent) {
        std::vector<Models::TunnelSnapshot> result;
        std::map<std::string, std::string> failures;
        for (const auto &owned : OwnedProfiles(agent)) {
            const auto &profile = owned.profile;
            std::string error;
            const auto status = ReadConnectionStatus([&] { return profile.ConnectionStatus(); }, error);
            if (!status) {
                failures.emplace(owned.id, std::move(error));
                continue;
            }
            Models::TunnelSnapshot info{};
            info.id = owned.id;
            switch (*status) {
                case VpnManagementConnectionStatus::Disconnected: info.status.value = Models::TunnelStatus::inactive; break;
                case VpnManagementConnectionStatus::Connecting: info.status.value = Models::TunnelStatus::activating; break;
                case VpnManagementConnectionStatus::Connected: info.status.value = Models::TunnelStatus::active; break;
                case VpnManagementConnectionStatus::Disconnecting: info.status.value = Models::TunnelStatus::deactivating; break;
                default: throw std::runtime_error("Windows returned an unknown VPN status.");
            }
            info.isEnabled = info.status.value != Models::TunnelStatus::inactive;
            if (info.status.value == Models::TunnelStatus::active) info.environment = Environment(profile);
            result.push_back(std::move(info));
        }
        observation_errors_ = std::move(failures);
        return result;
    });
}

std::map<std::string, std::string> WinRTTunnelStrategy::ObservationErrors() const {
    return observation_errors_;
}

void WinRTTunnelStrategy::Save(const Models::TaggedProfile &profile) {
    if (profile.id.empty()) throw std::invalid_argument("The profile ID is empty.");
    if (profile.name.empty()) throw std::invalid_argument("The profile name is empty.");
    WithAgent(canceled_, "Save profile", [&](const auto &agent) {
        const auto name = winrt::to_hstring(profile.name);
        const auto family = Family();
        VpnPlugInProfile existing{nullptr};
        std::vector<VpnPlugInProfile> previous_names;
        for (const auto &owned : OwnedProfiles(agent)) {
            if (owned.id != profile.id) continue;
            if (owned.profile.ConnectionStatus() != VpnManagementConnectionStatus::Disconnected)
                throw std::runtime_error("Disconnect the VPN before updating its configuration.");
            // Case-only renames refer to the same Windows entry: update it and
            // never queue that entry for deletion after saving.
            if (NamesEqual(owned.profile.ProfileName(), name)) existing = owned.profile;
            else previous_names.push_back(owned.profile);
        }
        using namespace winrt::Windows::Data::Xml::Dom;
        const XmlDocument document;
        auto root = document.CreateElement(L"PartoutProfile");
        root.SetAttribute(L"version", L"1");
        try {
            root.InnerText(winrt::to_hstring(profile.ToJson().Encode()));
        } catch (const Json::Error &) {
            throw std::runtime_error("Unable to encode the VPN profile.");
        }
        document.AppendChild(root);
        const auto xml = document.GetXml();
        if (xml.size() > 1024 * 1024)
            throw std::runtime_error("The encoded VPN configuration exceeds 1 MiB.");
        // Windows identifies updates by entry name. Never update another entry
        // just because its display name matches this profile.
        for (const auto &other : Await("Check VPN profile names", agent.GetProfilesAsync())) {
            if (!NamesEqual(other.ProfileName(), name))
                continue;
            const auto plugin = other.try_as<VpnPlugInProfile>();
            if (!plugin || plugin.VpnPluginPackageFamilyName() != family ||
                DecodeId(plugin.CustomConfiguration()) != profile.id)
                throw std::runtime_error("Another Windows VPN profile already uses this name.");
        }
        auto target = existing ? existing : VpnPlugInProfile{};
        target.ProfileName(name);
        target.VpnPluginPackageFamilyName(family);
        target.ServerUris().Clear();
        // Required by Windows; Partout obtains actual endpoints from the profile.
        target.ServerUris().Append(Uri(winrt::to_hstring(server_uri_)));
        target.CustomConfiguration(xml);
        target.RememberCredentials(false);
        // Despite its name, true makes the entry visible in Windows VPN Settings.
        target.RequireVpnClientAppUI(true);
        // Add the replacement first: if Windows rejects the name/configuration,
        // the old disconnected registration remains available.
        Check("Save VPN profile", existing ? Await("Update VPN profile", agent.UpdateProfileFromObjectAsync(target))
                       : Await("Add VPN profile", agent.AddProfileFromObjectAsync(target)));
        for (const auto &previous : previous_names) {
            Check("Remove renamed VPN profile", Await("Remove renamed VPN profile", agent.DeleteProfileAsync(previous)));
        }
    });
}

void WinRTTunnelStrategy::Connect(const std::string &id) {
    WithAgent(canceled_, "Connect profile", [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile) throw std::runtime_error("The Windows VPN profile is missing.");
        // Allow the native credential prompt and subsequent engine startup.
        Check("Connect VPN profile",
            Await("Connect VPN profile", agent.ConnectProfileAsync(profile),
                ConnectRequestTimeout
            )
        );
    });
}

void WinRTTunnelStrategy::ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) {
    WithAgent(canceled_, "Connect profile", [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile) throw std::runtime_error("The Windows VPN profile is missing.");
        const winrt::Windows::Security::Credentials::PasswordCredential password_credential(
            profile.ProfileName(), winrt::to_hstring(credentials.username), winrt::to_hstring(credentials.password)
        );
        Check("Connect VPN profile",
            Await("Connect VPN profile",
                agent.ConnectProfileWithPasswordCredentialAsync(profile, password_credential),
                ConnectRequestTimeout
            )
        );
    });
}

void WinRTTunnelStrategy::Disconnect(const std::string &id) {
    WithAgent(canceled_, "Disconnect profile", [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile || profile.ConnectionStatus() == VpnManagementConnectionStatus::Disconnected) return;
        Check("Disconnect VPN profile", Await("Disconnect VPN profile", agent.DisconnectProfileAsync(profile)));
    });
}

void WinRTTunnelStrategy::Remove(const std::string &id) {
    WithAgent(canceled_, "Remove profile", [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile) return;
        if (profile.ConnectionStatus() != VpnManagementConnectionStatus::Disconnected)
            throw std::runtime_error("The Windows VPN profile is still active.");
        Check("Delete VPN profile", Await("Delete VPN profile", agent.DeleteProfileAsync(profile)));
    });
}

void WinRTTunnelStrategy::Cancel() noexcept {
    canceled_.store(true);
}
}
