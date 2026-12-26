// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/shared/ModuleExtensions.h>
#include <partout/frontend/FakeTunnel.h>
#include <partout/frontend/BaseTunnel.h>
#include <cassert>
#include <functional>

namespace {
class Backend final : public Partout::BaseTunnel {
public:
    Partout::FakeTunnel fake;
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
        return fake.Fetch();
    }

    std::map<std::string, Partout::PartoutError> ReadErrors() const override {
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

    void SaveProfile(const Partout::Models::TaggedProfile &profile) override {
        ++saves;
        last_saved_name = profile.name;
        fake.Save(profile);
    }

    void StartConnection(const std::string &id) override {
        connections.push_back(id);
        SetStatus(id, Partout::Models::TunnelStatus::activating);
    }

    void StartWithCredentials(const std::string &id, const Partout::TunnelCredentials &value) override {
        credentials = value;
        StartConnection(id);
    }

    void StopConnection(const std::string &id) override {
        SetStatus(id, Partout::Models::TunnelStatus::deactivating);
    }

    void DeleteProfile(const std::string &id) override {
        removals.push_back(id);
        fake.Remove(id);
    }

    void OnCancel() noexcept override {
        canceled = true;
    }

    void SetStatus(const std::string &id, Partout::Models::TunnelStatus::eTunnelStatus status) {
        fake.SetStatus(id, status);
    }
};

Partout::Models::TaggedProfile Profile(const std::string &id) {
    Partout::Models::TaggedProfile profile{};
    profile.id = id;
    return profile;
}

void TestFakeTunnel() {
    using Status = Partout::Models::TunnelStatus;
    Partout::FakeTunnel fake(std::chrono::milliseconds(0));
    const auto profile = Profile("demo");
    fake.Save(profile);
    fake.Connect(profile);
    fake.Save(profile);
    const auto active = fake.Fetch();
    assert(active.size() == 1 && active.front().id == profile.id);
    assert(active.front().isEnabled && active.front().status.value == Status::active);
    fake.SetStatus(profile.id, Status::deactivating);
    try {
        fake.Connect(Profile("other"));
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == Partout::Models::PartoutErrorCode::timeout);
    }
    fake.Disconnect(profile.id);
    const auto inactive = fake.Fetch();
    assert(!inactive.front().isEnabled && inactive.front().status.value == Status::inactive);
    fake.Remove(profile.id);
    fake.Disconnect(profile.id);
    assert(fake.Fetch().empty());
    try {
        fake.SetStatus(profile.id, Partout::Models::TunnelStatus::active);
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == Partout::Models::PartoutErrorCode::invalidValue);
    }
}

void TestReloadDuringHandover() {
    using Status = Partout::Models::TunnelStatus;
    const auto current = Profile("current");
    auto target = Profile("target");
    target.name = "Office";
    for (const bool restored : {false, true}) {
        auto backend = std::make_unique<Backend>();
        auto *native = backend.get();
        auto &tunnel = *backend;
        tunnel.Save(current);
        native->SetStatus(current.id, Status::active);
        tunnel.Connect(target, Partout::TunnelCredentials{"user", "temporary"});
        assert(tunnel.PendingProfile() == target.id && native->connections.empty());

        auto latest = target;
        latest.name = "Home";
        std::vector<Partout::Models::TaggedProfile> snapshot{current};
        if (restored) snapshot.push_back(latest);
        tunnel.Prepare(snapshot);
        const auto saves = native->saves;
        native->SetStatus(current.id, Status::inactive);
        tunnel.Advance();
        if (restored) {
            assert(native->connections == std::vector<std::string>{target.id});
            assert(native->last_saved_name == latest.name);
            assert(native->credentials && native->credentials->password == "temporary");
        } else {
            assert(!tunnel.PendingProfile() && native->connections.empty());
            assert(!native->credentials && native->saves == saves);
        }
    }
}

void TestReloadDuringRemoval() {
    auto backend = std::make_unique<Backend>();
    auto *native = backend.get();
    auto &tunnel = *backend;
    const auto restored = Profile("restored");
    const auto deleted = Profile("deleted");
    for (const auto &profile : {restored, deleted}) {
        tunnel.Save(profile);
        native->SetStatus(profile.id, Partout::Models::TunnelStatus::active);
        tunnel.Remove(profile.id);
    }
    assert(native->removals.empty());
    tunnel.Prepare({restored});
    native->SetStatus(deleted.id, Partout::Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(native->removals == std::vector<std::string>{deleted.id});
    const auto snapshots = tunnel.Fetch();
    assert(snapshots.size() == 1 && snapshots.front().id == restored.id);
}

void TestSaveSupersedesRemoval() {
    auto backend = std::make_unique<Backend>();
    auto *native = backend.get();
    auto &tunnel = *backend;
    const auto profile = Profile("restored");
    tunnel.Save(profile);
    native->SetStatus(profile.id, Partout::Models::TunnelStatus::active);
    tunnel.Remove(profile.id);
    native->SetStatus(profile.id, Partout::Models::TunnelStatus::inactive);
    tunnel.Save(profile);
    tunnel.Advance();
    assert(native->removals.empty());
    assert(tunnel.Fetch().size() == 1);
}

void TestDeferredRemovalRetry() {
    auto backend = std::make_unique<Backend>();
    auto *native = backend.get();
    auto &tunnel = *backend;
    for (const auto &profile : {Profile("a"), Profile("b"), Profile("c")}) {
        tunnel.Save(profile);
        native->SetStatus(profile.id, Partout::Models::TunnelStatus::active);
        tunnel.Remove(profile.id);
        native->SetStatus(profile.id, Partout::Models::TunnelStatus::inactive);
    }

    native->errors.emplace("b", Partout::PartoutError({Partout::Models::PartoutErrorCode::ioFailure}));
    try {
        tunnel.Advance();
        assert(false);
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == Partout::Models::PartoutErrorCode::ioFailure);
    }
    assert((native->removals == std::vector<std::string>{"a", "c"}));

    // B remains unobservable throughout D's handover.
    tunnel.Connect(Profile("d"));
    assert(native->connections == std::vector<std::string>{"d"});
    native->SetStatus("d", Partout::Models::TunnelStatus::active);
    tunnel.Advance();
    assert(!tunnel.PendingProfile());

    native->errors.clear();
    tunnel.Advance();
    tunnel.Advance();
    assert((native->removals == std::vector<std::string>{"a", "c", "b"}));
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
}

using namespace Partout;

int main() {
    TestFakeTunnel();
    TestReloadDuringHandover();
    TestReloadDuringRemoval();
    TestSaveSupersedesRemoval();
    TestDeferredRemovalRetry();
    auto backend = std::make_unique<Backend>();
    auto *native = backend.get();
    auto &tunnel = *backend;
    const auto first = Profile("first");
    const auto second = Profile("second");
    tunnel.Save(first);
    tunnel.Save(second);
    tunnel.Save(first);
    assert(native->ReadSnapshots().size() == 2);
    tunnel.Fetch();
    assert(tunnel.AllEnvironments().size() == 2);
    assert(!tunnel.Environment("missing"));
    const auto environment = tunnel.Environment(first.id);
    assert(environment && !environment->EnvironmentData("dataCount"));
    const auto key = TunnelEnvironmentKeys::OpenVPN::ServerConfiguration;
    assert(!environment->EnvironmentValue(key));
    (*native->values)["first.OpenVPN.serverConfiguration"] = R"({"mtu":1400})";
    const auto configuration = environment->EnvironmentValue(key);
    assert(configuration && configuration->mtu == 1400);
    (*native->values)["second.OpenVPN.serverConfiguration"] = "null";
    assert(environment->RemoveEnvironmentValue(key));
    assert(!environment->EnvironmentData(key.name));
    assert(environment->RemoveEnvironmentValue(key.name));
    assert(tunnel.Environment(second.id)->EnvironmentData(key.name) == "null");
    (*native->values)["first.dataCount"] = R"({"received":3,"sent":4})";
    const auto count = environment->EnvironmentValue<Models::DataCount>("dataCount");
    assert(count && count->received == 3 && count->sent == 4);
    assert(!tunnel.Environment(second.id)->EnvironmentData("dataCount"));
    (*native->values)["first.dataCount"] = "null";
    assert(environment->EnvironmentData("dataCount") == "null");
    assert(!environment->EnvironmentValue<Models::DataCount>("dataCount"));
    native->SetStatus(first.id, Models::TunnelStatus::active);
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
    const auto saves = native->saves;
    assert(native->connections.empty());
    tunnel.Advance();
    assert(native->connections.empty());
    native->SetStatus(first.id, Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(native->connections == std::vector<std::string>{second.id});
    assert(native->credentials->password == "one-time");
    assert(native->saves == saves + 1 && native->last_saved_name == updated.name);
    tunnel.Save(first);
    assert(tunnel.PendingProfile() == second.id);
    native->SetStatus(second.id, Models::TunnelStatus::active);
    tunnel.Advance();
    assert(!tunnel.PendingProfile());
    tunnel.Save(first);

    // The tunnel translates untyped errors from its implementation.
    native->failure = std::make_exception_ptr(std::runtime_error("PRIVATE_SECRET"));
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
    native->failure = {};

    // Only connection and removal require observation.
    native->errors.insert_or_assign(first.id, Partout::PartoutError({Partout::Models::PartoutErrorCode::ioFailure}));
    tunnel.Save(first);
    Throws([&] {
        tunnel.Connect(first);
    });
    Throws([&] {
        tunnel.Remove(first.id);
    });
    const auto cause = std::make_exception_ptr(std::runtime_error("PRIVATE_SECRET"));
    native->errors.insert_or_assign(first.id, PartoutError({Models::PartoutErrorCode::timeout}, {}, cause));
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
    native->errors.clear();

    // A newer request supersedes the pending handover, including credentials.
    tunnel.Connect(first, credentials);
    tunnel.Connect(second);
    native->SetStatus(second.id, Models::TunnelStatus::inactive);
    native->credentials.reset();
    tunnel.Advance();
    assert(native->connections.back() == second.id);
    assert(!native->credentials);
    native->SetStatus(second.id, Models::TunnelStatus::inactive);
    Throws([&] {
        tunnel.Advance();
    });
    tunnel.Save(first);

    // Connect installs a new profile; removal waits for native disconnection.
    const auto third = Profile("third");
    tunnel.Connect(third);
    assert(native->connections.back() == third.id);
    assert(tunnel.PendingProfile() == third.id);
    tunnel.Remove(third.id);
    assert(!tunnel.PendingProfile());
    assert(native->ReadSnapshots().size() == 3);
    tunnel.Advance();
    assert(native->ReadSnapshots().size() == 3);
    native->SetStatus(third.id, Models::TunnelStatus::inactive);
    tunnel.Advance();
    assert(native->ReadSnapshots().size() == 2);

    assert(!tunnel.Environment(third.id));

    // Cancellation ends management without asking the backend to disconnect.
    tunnel.Connect(first);
    tunnel.Cancel();
    assert(native->canceled);
    Throws([&] {
        tunnel.Advance();
    });
    Throws([&] {
        tunnel.Save(first);
    });
    Throws([&] {
        tunnel.Connect(second);
    });
    assert(native->ReadSnapshots().front().status.value == Models::TunnelStatus::activating);
    return 0;
}
