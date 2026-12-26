// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/Tunnel.h>
#include "shared/Helpers.h"
#include <functional>
#include <partout/shared/ModuleExtensions.h>
#include <cassert>
#include <winrt/Windows.Foundation.h>

namespace {
using Code = Partout::Models::PartoutErrorCode;

void ExpectError(Code code, const std::function<void()> &operation) {
    try {
        operation();
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == code.value);
    }
}

void TestProfileChanges() {
    // The test runs in an STA. VPN management requires an MTA, so native
    // writes fail before any Windows VPN registrations can be changed.
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "OFFICE";
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first}); });
    ExpectError({Code::conflict}, [&] { backend.Save(second); });

    // A failed Windows write must still leave the latest persisted name
    // reserved. Renaming or removing its owner releases the previous name.
    first.name = "Home";
    ExpectError({Code::ioFailure}, [&] { backend.Save(first); });
    ExpectError({Code::ioFailure}, [&] { backend.Save(second); });
    second.name = "HOME";
    ExpectError({Code::conflict}, [&] { backend.Save(second); });
    ExpectError({Code::ioFailure}, [&] { backend.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { backend.Save(second); });
}

void TestRemovalAfterFailedSave() {
    Partout::WinRT::Tunnel tunnel("https://localhost", "tests");
    ExpectError({Code::invalidField}, [&] { tunnel.Remove(" "); });
    tunnel.Advance();
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    ExpectError({Code::ioFailure}, [&] { tunnel.Remove(profile.id); });

    // The failed save must no longer reserve the name, even when Fetch fails.
    profile.id = "b";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    // An empty snapshot drops B's save but should still retry A's deletion.
    ExpectError({Code::ioFailure}, [&] { tunnel.Prepare({}); });
    tunnel.Advance();
    profile.id = "a";
    ExpectError({Code::ioFailure}, [&] { tunnel.Save(profile); });
    tunnel.Advance();
}

void TestSnapshotReload() {
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile first{};
    first.id = "a";
    first.name = "Office";
    auto second = first;
    second.id = "b";
    second.name = "Home";
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first, second}); });

    // A snapshot can swap names even though individual saves would conflict.
    std::swap(first.name, second.name);
    ExpectError({Code::conflict}, [&] { backend.Save(first); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first, second}); });
    auto duplicate = second;
    duplicate.name = "HOME";
    ExpectError({Code::conflict}, [&] { backend.Save(duplicate); });

    // Only the explicit deletion should survive an empty snapshot.
    ExpectError({Code::ioFailure}, [&] { backend.Remove(first.id); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({}); });
    ExpectError({Code::ioFailure}, [&] { backend.Prepare({first}); });
    backend.Prepare({});
}

void TestTunnelValidation() {
    Partout::WinRT::Tunnel backend("https://localhost", "tests");
    Partout::Models::TaggedProfile profile{};
    profile.id = "a";
    profile.name = "Office";
    auto duplicate = profile;
    duplicate.id = "b";
    duplicate.name = "office";
    Partout::WinRT::Tunnel tunnel("https://localhost", "tests");
    ExpectError({Code::conflict}, [&] { tunnel.Validate(duplicate, {profile}); });
    auto renamed = profile;
    renamed.name = "OFFICE";
    tunnel.Validate(renamed, {profile});
    renamed.name = "Home";
    tunnel.Validate(renamed, {profile, duplicate});
    profile.name = "B\u00fcro";
    duplicate.name = "B\u00dcRO";
    ExpectError({Code::conflict}, [&] { tunnel.Validate(duplicate, {profile}); });
    duplicate.name = "B\u00fcro 2";
    tunnel.Validate(duplicate, {profile});
    duplicate.name = profile.name;
    tunnel.Cancel();
    ExpectError({Code::operationCancelled}, [&] { tunnel.Validate(renamed, {}); });
    ExpectError({Code::conflict}, [&] { backend.Prepare({profile, duplicate}); });
    backend.Prepare({});
    ExpectError({Code::invalidField}, [&] { backend.Save({}); });
    ExpectError({Code::invalidField}, [&] { backend.Remove("  "); });
    ExpectError({Code::invalidField}, [&] { backend.Disconnect(""); });
    backend.Cancel();
    ExpectError({Code::operationCancelled}, [&] { backend.Prepare({}); });
    ExpectError({Code::operationCancelled}, [&] { backend.Save(profile); });
    ExpectError({Code::operationCancelled}, [&] { backend.Fetch(); });
    ExpectError({Code::operationCancelled}, [&] { backend.Connect(profile); });
    ExpectError({Code::operationCancelled}, [&] { backend.Connect(profile, Partout::TunnelCredentials{}); });
    ExpectError({Code::operationCancelled}, [&] { backend.Disconnect(profile.id); });
    ExpectError({Code::operationCancelled}, [&] { backend.Remove(profile.id); });
}

void TestProfileCoder() {
    using Partout::WinRT::Coder::DecodeId;
    const std::string id = "a&b<\"c\">";
    assert(DecodeId(Partout::WinRT::Coder::EncodeId(id)) == id);
    assert(DecodeId(L"<PartoutProfile id='stable-id'/>").value() == "stable-id");
    assert(DecodeId(
        L"<PartoutProfile id='a&amp;b'><Metadata id='ignored'/>text</PartoutProfile>"
    ).value() == "a&b");
    assert(!DecodeId(L"malformed"));
    assert(!DecodeId(L"<PartoutProfile/>"));
    assert(!DecodeId(L"<PartoutProfile id=''/>"));
    assert(!DecodeId(L"<PartoutProfile id='   '/>"));
    assert(!DecodeId(L"<PartoutProfile id='broken>"));
    assert(!DecodeId(L"<Other id='x'/>"));
    assert(!DecodeId(L"<PartoutProfile><Metadata id='x'/></PartoutProfile>"));
    assert(!DecodeId(L"<!DOCTYPE x><PartoutProfile id='x'/>"));
}
}

namespace {
class Backend final : public Partout::WinRT::Tunnel {
public:
    explicit Backend(std::chrono::milliseconds timeout = HandoverTimeout)
        : Tunnel("https://localhost", "tests", timeout) {}

    std::vector<Partout::Models::TunnelSnapshot> snapshots;
    std::map<std::string, Partout::PartoutError> errors;
    std::optional<Partout::TunnelCredentials> credentials;
    std::vector<std::string> connections;
    std::vector<std::string> removals;
    std::string last_saved_name;
    unsigned saves = 0;
    bool canceled = false;
    std::exception_ptr failure;

    std::vector<Partout::Models::TunnelSnapshot> ReadSnapshots() override {
        if (failure) std::rethrow_exception(failure);
        return snapshots;
    }

    std::map<std::string, Partout::PartoutError> ObservationErrors() const override {
        return errors;
    }

    std::shared_ptr<std::map<std::string, std::string>> values =
        std::make_shared<std::map<std::string, std::string>>();

    std::optional<Partout::TunnelEnvironment> OpenEnvironment(const std::string &id) const override {
        return Partout::TunnelEnvironment(
            [values = values, id](const std::string &key) -> std::optional<std::string> {
                const auto it = values->find(id + "." + key);
                if (it == values->end()) return std::nullopt;
                return it->second;
            },
            [values = values, id](const std::string &key) {
                values->erase(id + "." + key);
                return true;
            }
        );
    }

    void Synchronize(
        std::map<std::string, std::optional<Partout::Models::TaggedProfile>> &pending,
        const std::optional<std::string> &requested
    ) override {
        if (!requested || requested->empty()) return;
        const auto &id = *requested;
        const auto profile = pending.extract(id);
        if (!profile) return;
        if (!profile.mapped()) {
            removals.push_back(id);
            std::erase_if(snapshots, [&](const auto &s) { return s.id == id; });
            return;
        }
        ++saves;
        last_saved_name = profile.mapped()->name;
        for (const auto &snapshot : snapshots) {
            if (snapshot.id == id) return;
        }
        auto &snapshot = snapshots.emplace_back();
        snapshot.id = id;
        snapshot.status.value = Partout::Models::TunnelStatus::inactive;
    }

    void SetConnection(const std::string &id, bool connect, const Partout::TunnelCredentials *value) override {
        if (connect) {
            connections.push_back(id);
            if (value) credentials = *value;
        }
        using Status = Partout::Models::TunnelStatus;
        SetStatus(id, connect ? Status::activating : Status::deactivating);
    }

    void Cancel() noexcept override {
        Tunnel::Cancel();
        canceled = true;
    }

    void SetStatus(const std::string &id, Partout::Models::TunnelStatus::eTunnelStatus status) {
        for (auto &snapshot : snapshots) {
            if (snapshot.id != id) continue;
            snapshot.status.value = status;
            snapshot.isEnabled = status != Partout::Models::TunnelStatus::inactive;
            return;
        }
        assert(false);
    }
};

Partout::Models::TaggedProfile Profile(const std::string &id) {
    Partout::Models::TaggedProfile profile{};
    profile.id = id;
    profile.name = id;
    return profile;
}

void TestHandoverTimeout() {
    Backend tunnel(std::chrono::milliseconds(0));
    tunnel.Save(Profile("demo"));
    tunnel.SetStatus("demo", Partout::Models::TunnelStatus::deactivating);
    ExpectError({Code::timeout}, [&] { tunnel.Connect(Profile("other")); });
}

void TestReloadDuringHandover() {
    using Status = Partout::Models::TunnelStatus;
    const auto current = Profile("current");
    auto target = Profile("target");
    target.name = "Office";
    for (const bool restored : {false, true}) {
        Backend tunnel;
        tunnel.Save(current);
        tunnel.SetStatus(current.id, Status::active);
        tunnel.Connect(target, Partout::TunnelCredentials{"user", "temporary"});
        assert(tunnel.PendingProfile() == target.id && tunnel.connections.empty());

        auto latest = target;
        latest.name = "Home";
        std::vector<Partout::Models::TaggedProfile> snapshot{current};
        if (restored) snapshot.push_back(latest);
        tunnel.Prepare(snapshot);
        const auto saves = tunnel.saves;
        tunnel.SetStatus(current.id, Status::inactive);
        tunnel.Advance();
        if (restored) {
            assert(tunnel.connections == std::vector<std::string>{target.id});
            assert(tunnel.last_saved_name == latest.name);
            assert(tunnel.credentials && tunnel.credentials->password == "temporary");
        } else {
            assert(!tunnel.PendingProfile() && tunnel.connections.empty());
            assert(!tunnel.credentials && tunnel.saves == saves);
        }
    }
}

void TestReloadDuringRemoval() {
    Backend tunnel;
    const auto restored = Profile("restored");
    const auto deleted = Profile("deleted");
    for (const auto &profile : {restored, deleted}) {
        tunnel.Save(profile);
        tunnel.SetStatus(profile.id, Partout::Models::TunnelStatus::active);
        tunnel.Remove(profile.id);
    }
    assert(tunnel.removals.empty());
    tunnel.Prepare({restored});
    tunnel.SetStatus(deleted.id, Partout::Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(tunnel.removals == std::vector<std::string>{deleted.id});
    const auto snapshots = tunnel.Fetch();
    assert(snapshots.size() == 1 && snapshots.front().id == restored.id);
}

void TestSaveSupersedesRemoval() {
    Backend tunnel;
    const auto profile = Profile("restored");
    tunnel.Save(profile);
    tunnel.SetStatus(profile.id, Partout::Models::TunnelStatus::active);
    tunnel.Remove(profile.id);
    tunnel.SetStatus(profile.id, Partout::Models::TunnelStatus::inactive);
    tunnel.Save(profile);
    tunnel.Advance();
    assert(tunnel.removals.empty());
    assert(tunnel.Fetch().size() == 1);
}

void TestDeferredRemovalRetry() {
    Backend tunnel;
    for (const auto &profile : {Profile("a"), Profile("b"), Profile("c")}) {
        tunnel.Save(profile);
        tunnel.SetStatus(profile.id, Partout::Models::TunnelStatus::active);
        tunnel.Remove(profile.id);
        tunnel.SetStatus(profile.id, Partout::Models::TunnelStatus::inactive);
    }

    tunnel.errors.emplace("b", Partout::PartoutError({Partout::Models::PartoutErrorCode::ioFailure}));
    try {
        tunnel.Advance();
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == Partout::Models::PartoutErrorCode::ioFailure);
    }
    assert((tunnel.removals == std::vector<std::string>{"a", "c"}));

    // B remains unobservable throughout D's handover.
    tunnel.Connect(Profile("d"));
    assert(tunnel.connections == std::vector<std::string>{"d"});
    tunnel.SetStatus("d", Partout::Models::TunnelStatus::active);
    tunnel.Advance();
    assert(!tunnel.PendingProfile());

    tunnel.errors.clear();
    tunnel.Advance();
    tunnel.Advance();
    assert((tunnel.removals == std::vector<std::string>{"a", "c", "b"}));
    const auto remaining = tunnel.Fetch();
    assert(remaining.size() == 1 && remaining.front().id == "d");
}

void Throws(const std::function<void()> &operation) {
    bool threw = false;
    try {
        operation();
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
}

void TestHandover() {
    using namespace Partout;
    TestReloadDuringHandover();
    TestReloadDuringRemoval();
    TestSaveSupersedesRemoval();
    TestDeferredRemovalRetry();
    Backend tunnel;
    const auto first = Profile("first");
    const auto second = Profile("second");
    tunnel.Save(first);
    tunnel.Save(second);
    tunnel.Save(first);
    assert(tunnel.ReadSnapshots().size() == 2);
    tunnel.Fetch();
    assert(tunnel.AllEnvironments().size() == 2);
    assert(!tunnel.Environment("missing"));
    const auto environment = tunnel.Environment(first.id);
    assert(environment && !environment->EnvironmentData("dataCount"));
    const auto key = TunnelEnvironmentKeys::OpenVPN::ServerConfiguration;
    assert(!environment->EnvironmentValue(key));
    (*tunnel.values)["first.OpenVPN.serverConfiguration"] = R"({"mtu":1400})";
    const auto configuration = environment->EnvironmentValue(key);
    assert(configuration && configuration->mtu == 1400);
    (*tunnel.values)["second.OpenVPN.serverConfiguration"] = "null";
    assert(environment->RemoveEnvironmentValue(key));
    assert(!environment->EnvironmentData(key.name));
    assert(environment->RemoveEnvironmentValue(key.name));
    assert(tunnel.Environment(second.id)->EnvironmentData(key.name) == "null");
    (*tunnel.values)["first.dataCount"] = R"({"received":3,"sent":4})";
    const auto count = environment->EnvironmentValue<Models::DataCount>("dataCount");
    assert(count && count->received == 3 && count->sent == 4);
    assert(!tunnel.Environment(second.id)->EnvironmentData("dataCount"));
    (*tunnel.values)["first.dataCount"] = "null";
    assert(environment->EnvironmentData("dataCount") == "null");
    assert(!environment->EnvironmentValue<Models::DataCount>("dataCount"));
    tunnel.SetStatus(first.id, Models::TunnelStatus::active);
    tunnel.Save(first);
    assert(tunnel.Fetch().front().status.value == Models::TunnelStatus::active);

    // Handover waits for observed disconnection and never persists login data.
    TunnelCredentials credentials{};
    credentials.username = "user";
    credentials.password = "one-time";
    tunnel.Connect(second, credentials);
    assert(tunnel.PendingProfile() == second.id);
    auto updated = second;
    updated.name = "Renamed";
    tunnel.Save(updated);
    tunnel.Save(first);
    const auto saves = tunnel.saves;
    assert(tunnel.connections.empty());
    tunnel.Advance();
    assert(tunnel.connections.empty());
    tunnel.SetStatus(first.id, Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(tunnel.connections == std::vector<std::string>{second.id});
    assert(tunnel.credentials->password == "one-time");
    assert(tunnel.saves == saves + 1 && tunnel.last_saved_name == updated.name);
    tunnel.Save(first);
    assert(tunnel.PendingProfile() == second.id);
    tunnel.SetStatus(second.id, Models::TunnelStatus::active);
    tunnel.Advance();
    assert(!tunnel.PendingProfile());
    tunnel.Save(first);

    // The tunnel translates untyped errors from its implementation.
    tunnel.failure = std::make_exception_ptr(std::runtime_error("PRIVATE_SECRET"));
    tunnel.Save(first);
    try {
        tunnel.Fetch();
        assert(false);
    } catch (const PartoutError &error) {
        assert(error.Code().value == Models::PartoutErrorCode::unhandled);
        assert(error.reason);
        try {
            std::rethrow_exception(error.reason);
        } catch (const std::runtime_error &cause) {
            assert(std::string(cause.what()) == "PRIVATE_SECRET");
        }
        assert(std::string(error.what()).find("PRIVATE_SECRET") == std::string::npos);
    }
    tunnel.failure = {};

    // Only connection and removal require observation.
    tunnel.errors.insert_or_assign(first.id, Partout::PartoutError({Partout::Models::PartoutErrorCode::ioFailure}));
    tunnel.Save(first);
    Throws([&] {
        tunnel.Connect(first);
    });
    Throws([&] {
        tunnel.Remove(first.id);
    });
    const auto cause = std::make_exception_ptr(std::runtime_error("PRIVATE_SECRET"));
    tunnel.errors.insert_or_assign(first.id, PartoutError({Models::PartoutErrorCode::timeout}, {}, cause));
    for (const auto &action : std::vector<std::function<void()>>{
        [&] { tunnel.Connect(first); }, [&] { tunnel.Remove(first.id); }
    }) {
        try {
            action();
            assert(false);
        } catch (const PartoutError &error) {
            assert(error.Code().value == Models::PartoutErrorCode::timeout && error.reason == cause);
        }
    }
    tunnel.errors.clear();

    // A newer request supersedes the pending handover, including credentials.
    tunnel.Connect(first, credentials);
    tunnel.Connect(second);
    tunnel.SetStatus(second.id, Models::TunnelStatus::inactive);
    tunnel.credentials.reset();
    tunnel.Advance();
    assert(tunnel.connections.back() == second.id);
    assert(!tunnel.credentials);
    tunnel.SetStatus(second.id, Models::TunnelStatus::inactive);
    Throws([&] {
        tunnel.Advance();
    });
    tunnel.Save(first);

    // Connect installs a new profile; removal waits for native disconnection.
    const auto third = Profile("third");
    tunnel.Connect(third);
    assert(tunnel.connections.back() == third.id);
    assert(tunnel.PendingProfile() == third.id);
    tunnel.Remove(third.id);
    assert(!tunnel.PendingProfile());
    assert(tunnel.ReadSnapshots().size() == 3);
    tunnel.Advance();
    assert(tunnel.ReadSnapshots().size() == 3);
    tunnel.SetStatus(third.id, Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(tunnel.ReadSnapshots().size() == 2);

    assert(!tunnel.Environment(third.id));

    // Cancellation ends management without asking the backend to disconnect.
    tunnel.Connect(first);
    tunnel.Cancel();
    assert(tunnel.canceled);
    Throws([&] {
        tunnel.Advance();
    });
    Throws([&] {
        tunnel.Save(first);
    });
    Throws([&] {
        tunnel.Connect(second);
    });
    assert(tunnel.ReadSnapshots().front().status.value == Models::TunnelStatus::activating);
}
}

int main() {
    TestHandoverTimeout();
    TestHandover();
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    TestProfileChanges();
    TestRemovalAfterFailedSave();
    TestSnapshotReload();
    TestTunnelValidation();
    TestProfileCoder();
}
