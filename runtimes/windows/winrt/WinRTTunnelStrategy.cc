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
#include <partout/Log.h>
#include "backend/Errors.h"
#include "backend/PersistentStore.h"
#include <appmodel.h>
#include <roapi.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <winrt/Windows.Security.Credentials.h>
#include <chrono>
#include <stdexcept>
#include <system_error>
#include <partout/PartoutError.h>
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

template<typename Operation>
auto Await(const Operation &operation,
           std::chrono::seconds timeout = Partout::WinRTTunnelStrategy::ManagementOperationTimeout
) {
    try {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (operation.Status() == winrt::Windows::Foundation::AsyncStatus::Started) {
            if ((cancellation && cancellation->load()) || std::chrono::steady_clock::now() >= deadline) {
                try {
                    operation.Cancel();
                } catch (...) {}
                throw Partout::PartoutError({cancellation && cancellation->load()
                    ? Partout::Models::PartoutErrorCode::operationCancelled
                    : Partout::Models::PartoutErrorCode::timeout});
            }
            std::this_thread::sleep_for(Partout::WinRTTunnelStrategy::AsyncPollInterval);
        }
        return operation.get();
    } catch (...) {
        throw Partout::WinRT::FromCurrentException();
    }
}

void Check(const char *operation, winrt::Windows::Networking::Vpn::VpnManagementErrorStatus status) {
    using Status = winrt::Windows::Networking::Vpn::VpnManagementErrorStatus;
    using Code = Partout::Models::PartoutErrorCode;
    auto code = Code::unhandled;
    switch (status) {
        case Status::Ok:
            return;
        case Status::AccessDenied:
            throw std::system_error(std::make_error_code(std::errc::permission_denied));
        case Status::GeneralAuthenticationFailure:
        case Status::UserNamePassword:
        case Status::EapFailure:
        case Status::SmartCardFailure:
        case Status::CertificateFailure:
            throw Partout::PartoutError({Code::authentication});
        case Status::DnsNotResolvable:
            throw Partout::PartoutError({Code::dnsFailure});
        case Status::InvalidXmlSyntax:
            code = Code::encoding;
            break;
        case Status::ProfileNameTooLong:
        case Status::ProfileInvalidAppId:
        case Status::CannotFindProfile:
        case Status::InvalidIP:
            code = Code::invalidValue;
            break;
        case Status::NoConnection:
            code = Code::linkNotActive;
            break;
        case Status::ServerConnection:
            code = Code::ioFailure;
            break;
        default: break;
    }
    const auto reason = std::make_exception_ptr(std::runtime_error(
        std::string(operation) + " rejected (VpnManagementErrorStatus=" +
        std::to_string(static_cast<int>(status)) + ")."
    ));
    throw Partout::PartoutError({code}, {}, reason);
}

winrt::hstring Family() {
    UINT32 length = 0;
    auto result = GetCurrentPackageFamilyName(&length, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER)
        throw std::system_error(result, std::system_category());
    std::wstring family(length, L'\0');
    result = GetCurrentPackageFamilyName(&length, family.data());
    if (result != ERROR_SUCCESS)
        throw std::system_error(result, std::system_category());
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
    for (const auto &item : Await(agent.GetProfilesAsync())) {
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

std::optional<Partout::Models::TunnelSnapshotEnvironment> ReadInterfaceEnvironment(
    const winrt::Windows::Networking::Vpn::VpnPlugInProfile &profile
) {
    // VpnManagementAgent has no counters. Resolve only this VPN's interface;
    // never substitute physical-adapter or machine-wide traffic.
    MIB_IF_ROW2 row{};
    if (ConvertInterfaceAliasToLuid(profile.ProfileName().c_str(), &row.InterfaceLuid) != NO_ERROR ||
        GetIfEntry2(&row) != NO_ERROR) return std::nullopt;
    return Partout::WinRTTunnelStrategy::InterfaceEnvironment(row);
}

// Environment handles may outlive the agent and run on an existing UI apartment.
template<typename Action>
auto WithLocalSettings(Action action) {
    const auto result = RoInitialize(RO_INIT_MULTITHREADED);
    if (result != RPC_E_CHANGED_MODE) winrt::check_hresult(result);
    const auto value = action();
    if (SUCCEEDED(result)) RoUninitialize();
    return value;
}

template<typename Action>
auto WithAgent(const std::atomic_bool &canceled, Action action) {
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
    } catch (...) {
        throw Partout::WinRT::FromCurrentException();
    }
}
} // namespace

using namespace winrt::Windows::Networking::Vpn;
using namespace winrt::Windows::Foundation;

namespace Partout {
bool WinRTTunnelStrategy::NamesEqual(const winrt::hstring &left, const winrt::hstring &right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<TunnelEnvironment> WinRTTunnelStrategy::Environment(const std::string &id) const {
    if (id.empty()) return std::nullopt;
    const PersistentStore store(environment_prefix_, id);
    return TunnelEnvironment(
        [store](const std::string &key) {
            return WithLocalSettings([&] { return store.ReadEnvironmentValue(key); });
        },
        [store](const std::string &key) {
            return WithLocalSettings([&] { return store.SetEnvironmentValue(key.c_str(), nullptr); });
        }
    );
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
    const std::function<VpnManagementConnectionStatus()> &read, std::optional<PartoutError> &error
) {
    error.reset();
    try {
        return read();
    } catch (...) {
        error = WinRT::FromCurrentException();
        return std::nullopt;
    }
}

WinRTTunnelStrategy::WinRTTunnelStrategy(
    const std::string &server_uri, std::string environment_prefix
) : server_uri_(server_uri), environment_prefix_(std::move(environment_prefix)) {
    if (server_uri_.empty() || environment_prefix_.empty()) {
        throw PartoutError({Models::PartoutErrorCode::invalidValue});
    }
    Log::AppendInfo("Partout::Tunnel initialized\n");
}

WinRTTunnelStrategy::~WinRTTunnelStrategy() = default;

std::vector<Models::TunnelSnapshot> WinRTTunnelStrategy::Fetch() {
    return WithAgent(canceled_, [&](const auto &agent) {
        std::vector<Models::TunnelSnapshot> result;
        std::map<std::string, PartoutError> failures;
        for (const auto &owned : OwnedProfiles(agent)) {
            const auto &profile = owned.profile;
            std::optional<PartoutError> error;
            const auto status = ReadConnectionStatus([&] { return profile.ConnectionStatus(); }, error);
            if (!status) {
                failures.emplace(owned.id, std::move(*error));
                continue;
            }
            Models::TunnelSnapshot info{};
            info.id = owned.id;
            switch (*status) {
                case VpnManagementConnectionStatus::Disconnected: info.status.value = Models::TunnelStatus::inactive; break;
                case VpnManagementConnectionStatus::Connecting: info.status.value = Models::TunnelStatus::activating; break;
                case VpnManagementConnectionStatus::Connected: info.status.value = Models::TunnelStatus::active; break;
                case VpnManagementConnectionStatus::Disconnecting: info.status.value = Models::TunnelStatus::deactivating; break;
                default:
                    failures.emplace(owned.id, PartoutError({Models::PartoutErrorCode::decoding}));
                    continue;
            }
            info.isEnabled = info.status.value != Models::TunnelStatus::inactive;
            if (const auto environment = Environment(owned.id)) {
                info.environment = environment->SnapshotEnvironment(info.status);
            }
            if (!info.environment && info.status.value == Models::TunnelStatus::active) {
                info.environment = ReadInterfaceEnvironment(profile);
            }
            result.push_back(std::move(info));
        }
        observation_errors_ = std::move(failures);
        return result;
    });
}

std::map<std::string, PartoutError> WinRTTunnelStrategy::ObservationErrors() const {
    return observation_errors_;
}

void WinRTTunnelStrategy::Save(const Models::TaggedProfile &profile) {
    if (profile.id.empty()) throw PartoutError({Models::PartoutErrorCode::invalidField});
    if (profile.name.empty()) throw PartoutError({Models::PartoutErrorCode::invalidField});
    WithAgent(canceled_, [&](const auto &agent) {
        const auto name = winrt::to_hstring(profile.name);
        const auto family = Family();
        VpnPlugInProfile existing{nullptr};
        std::vector<VpnPlugInProfile> previous_names;
        for (const auto &owned : OwnedProfiles(agent)) {
            if (owned.id != profile.id) continue;
            if (owned.profile.ConnectionStatus() != VpnManagementConnectionStatus::Disconnected)
                throw PartoutError({Models::PartoutErrorCode::invalidValue});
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
            throw PartoutError({Models::PartoutErrorCode::encoding}, {}, std::current_exception());
        }
        document.AppendChild(root);
        const auto xml = document.GetXml();
        if (xml.size() > 1024 * 1024)
            throw PartoutError({Models::PartoutErrorCode::invalidValue});
        // Windows identifies updates by entry name. Never update another entry
        // just because its display name matches this profile.
        for (const auto &other : Await(agent.GetProfilesAsync())) {
            if (!NamesEqual(other.ProfileName(), name))
                continue;
            const auto plugin = other.try_as<VpnPlugInProfile>();
            if (!plugin || plugin.VpnPluginPackageFamilyName() != family ||
                DecodeId(plugin.CustomConfiguration()) != profile.id)
                throw PartoutError({Models::PartoutErrorCode::invalidField});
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
        Check("Save VPN profile", existing ? Await(agent.UpdateProfileFromObjectAsync(target))
                       : Await(agent.AddProfileFromObjectAsync(target)));
        for (const auto &previous : previous_names) {
            Check("Remove renamed VPN profile", Await(agent.DeleteProfileAsync(previous)));
        }
    });
}

void WinRTTunnelStrategy::Connect(const std::string &id) {
    WithAgent(canceled_, [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile) throw PartoutError({Models::PartoutErrorCode::invalidValue});
        // Allow the native credential prompt and subsequent engine startup.
        Check("Connect VPN profile",
            Await(agent.ConnectProfileAsync(profile),
                ConnectRequestTimeout
            )
        );
    });
}

void WinRTTunnelStrategy::ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) {
    WithAgent(canceled_, [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile) throw PartoutError({Models::PartoutErrorCode::invalidValue});
        const winrt::Windows::Security::Credentials::PasswordCredential password_credential(
            profile.ProfileName(), winrt::to_hstring(credentials.username), winrt::to_hstring(credentials.password)
        );
        Check("Connect VPN profile",
            Await(agent.ConnectProfileWithPasswordCredentialAsync(profile, password_credential),
                ConnectRequestTimeout
            )
        );
    });
}

void WinRTTunnelStrategy::Disconnect(const std::string &id) {
    WithAgent(canceled_, [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (!profile || profile.ConnectionStatus() == VpnManagementConnectionStatus::Disconnected) return;
        Check("Disconnect VPN profile", Await(agent.DisconnectProfileAsync(profile)));
    });
}

void WinRTTunnelStrategy::Remove(const std::string &id) {
    WithAgent(canceled_, [&](const auto &agent) {
        const auto profile = Find(agent, id);
        if (profile) {
            if (profile.ConnectionStatus() != VpnManagementConnectionStatus::Disconnected)
                throw PartoutError({Models::PartoutErrorCode::invalidValue});
            Check("Delete VPN profile", Await(agent.DeleteProfileAsync(profile)));
        }
        PersistentStore(environment_prefix_, id).Clear();
    });
}

void WinRTTunnelStrategy::Cancel() noexcept {
    canceled_.store(true);
}
}
