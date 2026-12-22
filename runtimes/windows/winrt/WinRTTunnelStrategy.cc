// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <winsock2.h>
#include <ws2ipdef.h>
#include <netioapi.h>
#include <partout/winrt/WinRTTunnelStrategy.h>
#include "backend/Errors.h"
#include "backend/PersistentStore.h"
#include <appmodel.h>
#include <roapi.h>
#include <iphlpapi.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Networking.Vpn.h>
#include <atomic>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Security.Credentials.h>
#include <chrono>
#include <limits>
#include <thread>

namespace {
namespace Vpn = winrt::Windows::Networking::Vpn;
using Status = Vpn::VpnManagementConnectionStatus;
using Code = Partout::Models::PartoutErrorCode;
using Coder = Partout::WinRTTunnelStrategy::Coder;
// A missing profile requests deletion. Release profile data as soon as the write succeeds.
using PendingProfiles = std::map<std::string, std::optional<Partout::Models::TaggedProfile>>;

constexpr wchar_t RootElementName[] = L"PartoutProfile";
constexpr wchar_t IdFieldName[] = L"id";
namespace Xml = winrt::Windows::Data::Xml::Dom;

winrt::hstring EncodeId(const Partout::Models::TaggedProfile &profile) {
    const Xml::XmlDocument xml;
    const auto element = xml.CreateElement(RootElementName);
    element.SetAttribute(IdFieldName, winrt::to_hstring(profile.id));
    xml.AppendChild(element);
    return xml.GetXml();
}

std::optional<Partout::Models::TaggedProfile> DecodeId(const winrt::hstring &configuration) try {
    if (configuration.empty() || configuration.size() > 1024 * 1024) return {};
    const Xml::XmlLoadSettings options;
    options.ProhibitDtd(true);
    options.ResolveExternals(false);
    options.MaxElementDepth(8);
    const Xml::XmlDocument xml;
    xml.LoadXml(configuration, options);
    const auto element = xml.DocumentElement();
    if (!element || element.TagName() != RootElementName) return {};
    Partout::Models::TaggedProfile profile{};
    profile.id = winrt::to_string(element.GetAttribute(IdFieldName));
    if (profile.id.find_first_not_of(" \t\r\n") == std::string::npos) return {};
    return profile;
} catch (const winrt::hresult_error &) {
    return {};
}

void CheckCancellation(const std::atomic_bool &cancelled) {
    if (cancelled) throw Partout::PartoutError({Code::operationCancelled});
}

// Native cancellation is best effort. Never wait for the provider to acknowledge it.
template<class Start>
auto Run(const std::atomic_bool &cancelled, Start start, std::chrono::seconds timeout = std::chrono::seconds(60)) {
    CheckCancellation(cancelled);
    const auto operation = start();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    using State = winrt::Windows::Foundation::AsyncStatus;
    auto state = operation.Status();
    while (state == State::Started) {
        if (cancelled || std::chrono::steady_clock::now() >= deadline) {
            try {
                operation.Cancel();
            } catch (...) {
                // Preserve the original cancellation or deadline.
            }
            CheckCancellation(cancelled);
            throw Partout::PartoutError({Code::timeout});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        state = operation.Status();
    }
    CheckCancellation(cancelled);
    if (state == State::Canceled) throw Partout::PartoutError({Code::operationCancelled});
    return operation.GetResults();
}

class Apartment final {
public:
    explicit Apartment(bool allow_sta = false) {
        // Keep cached WinRT factories valid between short-lived worker apartments.
        static const auto cookie = [] {
            CO_MTA_USAGE_COOKIE value{};
            winrt::check_hresult(CoIncrementMTAUsage(&value));
            return value;
        }();
        (void)cookie;
        const auto hr = RoInitialize(RO_INIT_MULTITHREADED);
        if (allow_sta && hr == RPC_E_CHANGED_MODE) return;
        winrt::check_hresult(hr);
        initialized_ = true;
    }

    ~Apartment() {
        if (initialized_) RoUninitialize();
    }

    Apartment(const Apartment &) = delete;
    Apartment &operator=(const Apartment &) = delete;
private:
    bool initialized_ = false;
};

void CheckResult(Vpn::VpnManagementErrorStatus result) {
    using Error = Vpn::VpnManagementErrorStatus;
    switch (result) {
        case Error::Ok:
            return;
        case Error::AccessDenied:
            throw winrt::hresult_access_denied();
        case Error::CertificateFailure:
        case Error::SmartCardFailure:
        case Error::EapFailure:
        case Error::GeneralAuthenticationFailure:
        case Error::UserNamePassword:
            throw Partout::PartoutError({Code::authentication});
        case Error::DnsNotResolvable:
            throw Partout::PartoutError({Code::dnsFailure});
        case Error::NoConnection:
            throw Partout::PartoutError({Code::linkNotActive});
        case Error::InvalidXmlSyntax:
            throw Partout::PartoutError({Code::encoding});
        case Error::ProfileInvalidAppId:
        case Error::ProfileNameTooLong:
        case Error::InvalidIP:
        case Error::CannotFindProfile:
            throw Partout::PartoutError({Code::invalidValue});
        default:
            throw Partout::PartoutError({Code::ioFailure}, {}, std::make_exception_ptr(
                std::runtime_error("VpnManagementErrorStatus " + std::to_string(static_cast<int>(result)))
            ));
    }
}

winrt::hstring PackageFamily() {
    wchar_t buffer[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = ARRAYSIZE(buffer);
    winrt::check_win32(GetCurrentPackageFamilyName(&length, buffer));
    return winrt::hstring(buffer);
}

bool NamesEqual(const winrt::hstring &a, const winrt::hstring &b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<Status> ReadConnectionStatus(const Vpn::VpnPlugInProfile &profile, std::optional<Partout::PartoutError> &error) {
    try {
        return profile.ConnectionStatus();
    } catch (...) {
        error = Partout::WinRT::FromCurrentException();
        return {};
    }
}

std::optional<Partout::Models::TunnelSnapshotEnvironment> InterfaceEnvironment(const MIB_IF_ROW2 &row) {
    if (row.OperStatus != IfOperStatusUp || (row.Type != IF_TYPE_PPP && row.Type != IF_TYPE_TUNNEL)) return {};
    constexpr auto limit = static_cast<ULONG64>(std::numeric_limits<int64_t>::max());
    if (row.InOctets > limit || row.OutOctets > limit) return {};
    Partout::Models::TunnelSnapshotEnvironment result{};
    result.connectionStatus.value = Partout::Models::ConnectionStatus::connected;
    result.dataCount.sent = static_cast<int64_t>(row.OutOctets);
    result.dataCount.received = static_cast<int64_t>(row.InOctets);
    return result;
}

void CheckNameOwner(const winrt::hstring &name, const winrt::hstring &existing, bool same_profile) {
    if (!same_profile && NamesEqual(name, existing)) throw Partout::PartoutError({Code::conflict});
}

struct Registration final {
    winrt::hstring name;
    std::optional<std::string> id;
    Vpn::VpnPlugInProfile plugin{nullptr};
};

// Keep all WinRT objects on the calling worker and within its apartment.
class Session final {
public:
    Session(const std::atomic_bool &cancelled, const Coder &coder)
        : cancelled_(cancelled), coder_(coder) {}

    std::vector<Registration> List() const {
        const auto profiles = Run(cancelled_, [&] {
            return agent_.GetProfilesAsync();
        });
        std::vector<Registration> entries;
        for (const auto &profile : profiles) {
            CheckCancellation(cancelled_);
            Registration item{profile.ProfileName(), {}, profile.try_as<Vpn::VpnPlugInProfile>()};
            if (item.plugin && item.plugin.VpnPluginPackageFamilyName() == family_) {
                if (auto decoded = coder_.decode(item.plugin.CustomConfiguration()); decoded && !decoded->id.empty())
                    item.id = std::move(decoded->id);
            }
            // Registrations without a recognized ID still reserve their Windows VPN name.
            entries.push_back(std::move(item));
        }
        return entries;
    }

    void Delete(const Vpn::VpnPlugInProfile &profile) const {
        CheckResult(Run(cancelled_, [&] {
            return agent_.DeleteProfileAsync(profile);
        }));
    }

    void Apply(const std::string &id, const std::string &uri, const PendingProfiles &pending) {
        const auto &profile = pending.at(id);
        const auto name = profile ? winrt::to_hstring(profile->name) : winrt::hstring{};
        bool reassigned = false;
        Vpn::VpnPlugInProfile match{nullptr};
        std::vector<Vpn::VpnPlugInProfile> obsolete;
        if (!registrations_) registrations_ = List();
        for (const auto &entry : *registrations_) {
            if (profile && NamesEqual(name, entry.name)) {
                // Source names are unique. A different pending owner is being
                // renamed or deleted, so its Windows name can be reused.
                reassigned = entry.id != id;
                if (reassigned && (!entry.id || !pending.count(*entry.id)))
                    throw Partout::PartoutError({Code::conflict});
                match = entry.plugin;
            } else if (entry.id == id) {
                obsolete.push_back(entry.plugin);
            }
        }
        for (const auto &old : obsolete) {
            if (old.ConnectionStatus() != Status::Disconnected)
                throw Partout::PartoutError({Code::invalidValue});
        }
        if (profile) {
            const auto target = match && !reassigned ? match : Vpn::VpnPlugInProfile{};
            target.ProfileName(name);
            target.VpnPluginPackageFamilyName(family_);
            target.CustomConfiguration(coder_.encode(*profile));
            target.RememberCredentials(false);
            target.RequireVpnClientAppUI(true);
            const auto servers = target.ServerUris();
            servers.Clear();
            servers.Append(winrt::Windows::Foundation::Uri(winrt::to_hstring(uri)));
            CheckResult(Run(cancelled_, [&] {
                return match ? agent_.UpdateProfileFromObjectAsync(target) : agent_.AddProfileFromObjectAsync(target);
            }));
        }
        // Windows keys profiles by name. Retire the old name only after the new one exists.
        if (reassigned || !obsolete.empty()) registrations_.reset();
        for (const auto &old : obsolete) Delete(old);
    }

    void SetConnection(const std::string &id, bool connect, const Partout::TunnelCredentials *credentials) const {
        for (const auto &entry : List()) {
            if (entry.id != id) continue;
            const auto &profile = entry.plugin;
            if (!connect) {
                if (profile.ConnectionStatus() == Status::Disconnected) continue;
                CheckResult(Run(cancelled_, [&] {
                    return agent_.DisconnectProfileAsync(profile);
                }));
                continue;
            }
            CheckResult(Run(cancelled_, [&] {
                if (!credentials) return agent_.ConnectProfileAsync(profile);
                const winrt::Windows::Security::Credentials::PasswordCredential password(
                    entry.name, winrt::to_hstring(credentials->username), winrt::to_hstring(credentials->password)
                );
                return agent_.ConnectProfileWithPasswordCredentialAsync(profile, password);
            }, std::chrono::seconds(120)));
            return;
        }
        if (connect) throw Partout::PartoutError({Code::invalidValue});
    }

private:
    const std::atomic_bool &cancelled_;
    const Coder &coder_;
    Apartment apartment_;
    winrt::hstring family_ = PackageFamily();
    Vpn::VpnManagementAgent agent_;
    std::optional<std::vector<Registration>> registrations_;
};
}

namespace Partout::WinRT {
struct ProfileView final {
    std::map<std::string, winrt::hstring> names;
    PendingProfiles pending;

    void Prepare(const std::vector<Models::TaggedProfile> &profiles, const std::atomic_bool &cancelled) {
        ProfileView snapshot;
        snapshot.has_snapshot_ = true;
        for (const auto &profile : profiles) {
            CheckCancellation(cancelled);
            snapshot.Save(profile);
        }
        // Retry explicit deletions unless the snapshot restored the ID.
        for (const auto &[id, profile] : pending) {
            CheckCancellation(cancelled);
            if (!profile && !snapshot.names.count(id)) snapshot.pending.emplace(id, std::nullopt);
        }
        *this = std::move(snapshot);
    }

    bool Tracks(const std::string &id) const {
        return !has_snapshot_ || names.count(id) || pending.count(id);
    }

    void Save(const Models::TaggedProfile &profile) {
        ValidateId(profile.id);
        if (profile.name.empty() || profile.name.find('\0') != std::string::npos)
            throw PartoutError({Models::PartoutErrorCode::invalidField});
        const auto name = winrt::to_hstring(profile.name);
        for (const auto &[id, other] : names) {
            CheckNameOwner(name, other, id == profile.id);
        }
        names[profile.id] = name;
        pending.insert_or_assign(profile.id, profile);
    }

    void Remove(const std::string &id) {
        ValidateId(id);
        names.erase(id);
        pending.insert_or_assign(id, std::nullopt);
    }

private:
    static void ValidateId(const std::string &id) {
        if (id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos)
            throw PartoutError({Models::PartoutErrorCode::invalidField});
    }

    bool has_snapshot_ = false;
};
}

namespace Partout {
WinRTTunnelStrategy::Coder WinRTTunnelStrategy::Coder::Default() {
    return {EncodeId, DecodeId};
}

struct WinRTTunnelStrategy::Impl final {
    Impl(std::string uri, std::string prefix, Coder profile_coder)
        : server_uri(std::move(uri)), environment_prefix(std::move(prefix)), coder(std::move(profile_coder)) {
        if (server_uri.empty() || environment_prefix.empty() || !coder.encode || !coder.decode)
            throw PartoutError({Code::invalidValue});
    }

    void Synchronize(const std::optional<std::string> &requested);
    void SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials);

    std::string server_uri;
    std::string environment_prefix;
    Coder coder;
    WinRT::ProfileView view;
    std::atomic_bool cancelled{false};
    std::map<std::string, PartoutError> errors;
};

// With no requested ID, suppress failures. An empty ID reports the first
// failure, and a nonempty ID reports only its own. Cancellation always propagates.
void WinRTTunnelStrategy::Impl::Synchronize(const std::optional<std::string> &requested) {
    std::optional<Session> session;
    std::optional<PartoutError> failure;
    for (auto it = view.pending.begin(); it != view.pending.end();) {
        const auto &[id, profile] = *it;
        try {
            CheckCancellation(cancelled);
            if (!session) session.emplace(cancelled, coder);
            session->Apply(id, server_uri, view.pending);
            if (!profile) PersistentStore(environment_prefix, id).Clear();
        } catch (...) {
            const auto error = WinRT::FromCurrentException();
            if (error.Code().value == Models::PartoutErrorCode::operationCancelled) throw error;
            // A failed retry for another ID must not prevent this operation.
            if (requested && (*requested == id || (requested->empty() && !failure))) failure = error;
            ++it;
            continue;
        }
        it = view.pending.erase(it);
    }
    if (failure) throw *failure;
}

void WinRTTunnelStrategy::Impl::SetConnection(const std::string &id, bool connect, const TunnelCredentials *credentials) try {
    CheckCancellation(cancelled);
    if (id.empty()) throw PartoutError({Code::invalidField});
    if (connect) Synchronize(id);
    Session(cancelled, coder).SetConnection(id, connect, credentials);
    if (!connect) Synchronize(std::nullopt);
} catch (...) {
    throw WinRT::FromCurrentException();
}

WinRTTunnelStrategy::WinRTTunnelStrategy(
    std::string server_uri, std::string environment_prefix, Coder coder
) : impl_(std::make_unique<Impl>(std::move(server_uri), std::move(environment_prefix), std::move(coder))) {}

WinRTTunnelStrategy::~WinRTTunnelStrategy() = default;

void WinRTTunnelStrategy::Validate(
    const Models::TaggedProfile &candidate, const std::vector<Models::TaggedProfile> &profiles
) const try {
    CheckCancellation(impl_->cancelled);
    const auto name = winrt::to_hstring(candidate.name);
    for (const auto &profile : profiles) {
        CheckCancellation(impl_->cancelled);
        CheckNameOwner(name, winrt::to_hstring(profile.name), candidate.id == profile.id);
    }
} catch (...) {
    throw WinRT::FromCurrentException();
}

void WinRTTunnelStrategy::Prepare(const std::vector<Models::TaggedProfile> &profiles) try {
    CheckCancellation(impl_->cancelled);
    impl_->view.Prepare(profiles, impl_->cancelled);
    impl_->Synchronize(std::string{});
} catch (...) {
    throw WinRT::FromCurrentException();
}

void WinRTTunnelStrategy::Save(const Models::TaggedProfile &profile) try {
    CheckCancellation(impl_->cancelled);
    impl_->view.Save(profile);
    impl_->Synchronize(profile.id);
} catch (...) {
    throw WinRT::FromCurrentException();
}

void WinRTTunnelStrategy::WillRemove(const std::string &id) {
    CheckCancellation(impl_->cancelled);
    impl_->view.Remove(id);
}

void WinRTTunnelStrategy::Remove(const std::string &id) try {
    WillRemove(id);
    impl_->Synchronize(id);
} catch (...) {
    throw WinRT::FromCurrentException();
}

void WinRTTunnelStrategy::Connect(const std::string &id) {
    impl_->SetConnection(id, true, nullptr);
}

void WinRTTunnelStrategy::ConnectWithCredentials(const std::string &id, const TunnelCredentials &credentials) {
    impl_->SetConnection(id, true, &credentials);
}

void WinRTTunnelStrategy::Disconnect(const std::string &id) {
    impl_->SetConnection(id, false, nullptr);
}

void WinRTTunnelStrategy::Cancel() noexcept {
    impl_->cancelled = true;
}

std::optional<TunnelEnvironment> WinRTTunnelStrategy::Environment(const std::string &id) const {
    if (id.empty()) return {};
    const PersistentStore store(impl_->environment_prefix, id);
    return TunnelEnvironment(
        [store](const std::string &key) {
            const Apartment apartment(true);
            return store.ReadEnvironmentValue(key);
        },
        [store](const std::string &key) {
            const Apartment apartment(true);
            return store.SetEnvironmentValue(key.c_str(), nullptr);
        }
    );
}

std::map<std::string, PartoutError> WinRTTunnelStrategy::ObservationErrors() const {
    return impl_->errors;
}

std::vector<Models::TunnelSnapshot> WinRTTunnelStrategy::Fetch() try {
    CheckCancellation(impl_->cancelled);
    const Session session(impl_->cancelled, impl_->coder);
    std::vector<Models::TunnelSnapshot> snapshots;
    std::map<std::string, PartoutError> errors;
    std::map<std::string, size_t> indices;
    for (const auto &entry : session.List()) {
        CheckCancellation(impl_->cancelled);
        if (!entry.id || !impl_->view.Tracks(*entry.id)) continue;
        std::optional<PartoutError> error;
        const auto status = ReadConnectionStatus(entry.plugin, error);
        if (!status) {
            if (error->Code().value == Code::operationCancelled) throw *error;
            errors.emplace(*entry.id, *error);
            continue;
        }
        Models::TunnelSnapshot snapshot{};
        snapshot.id = *entry.id;
        switch (*status) {
            case Status::Disconnected:
                snapshot.status.value = Models::TunnelStatus::inactive;
                break;
            case Status::Disconnecting:
                snapshot.status.value = Models::TunnelStatus::deactivating;
                break;
            case Status::Connecting:
                snapshot.status.value = Models::TunnelStatus::activating;
                break;
            case Status::Connected:
                snapshot.status.value = Models::TunnelStatus::active;
                break;
            default:
                errors.emplace(snapshot.id, PartoutError({Code::decoding}));
                continue;
        }
        snapshot.isEnabled = *status != Status::Disconnected;
        snapshot.environment = Environment(snapshot.id)->SnapshotEnvironment(snapshot.status);
        if (!snapshot.environment && *status == Status::Connected) {
            MIB_IF_ROW2 row{};
            if (ConvertInterfaceAliasToLuid(entry.name.c_str(), &row.InterfaceLuid) == NO_ERROR &&
                GetIfEntry2(&row) == NO_ERROR) {
                snapshot.environment = InterfaceEnvironment(row);
            }
        }
        // A partially completed rename can leave both aliases. Keep the live one.
        const auto [it, inserted] = indices.emplace(snapshot.id, snapshots.size());
        if (inserted) snapshots.push_back(std::move(snapshot));
        else if (snapshot.isEnabled) snapshots[it->second] = std::move(snapshot);
    }
    impl_->errors = std::move(errors);
    return snapshots;
} catch (...) {
    throw WinRT::FromCurrentException();
}
}
