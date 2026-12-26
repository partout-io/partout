// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/Json.h>
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <partout/models/TunnelStatus.h>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace Partout {
template<typename T>
struct TunnelEnvironmentKey final {
    const char *name;
};

class TunnelEnvironment final {
public:
    static constexpr char ConnectionStatusKey[] = "connectionStatus";
    static constexpr char DataCountKey[] = "dataCount";
    static constexpr char LastErrorCodeKey[] = "lastErrorCode";

    using Read = std::function<std::optional<std::string>(const std::string &)>;
    using Remove = std::function<bool(const std::string &)>;

    explicit TunnelEnvironment(Read read, Remove remove = {})
        : read_(std::move(read)), remove_(std::move(remove)) {}

    // Raw UTF-8 JSON. A stored JSON null is distinct from a missing key.
    std::optional<std::string> EnvironmentData(const std::string &key) const noexcept {
        if (key.empty() || !read_) return std::nullopt;
        try {
            return read_(key);
        } catch (...) {
            return std::nullopt;
        }
    }

    template<typename T>
    std::optional<T> EnvironmentValue(const std::string &key) const noexcept {
        const auto data = EnvironmentData(key);
        if (!data) return std::nullopt;
        try {
            return Json::Parse(*data).Get<T>();
        } catch (...) {
            return std::nullopt;
        }
    }

    template<typename T>
    std::optional<T> EnvironmentValue(TunnelEnvironmentKey<T> key) const {
        return EnvironmentValue<T>(key.name);
    }

    // Removing an absent key succeeds. Read-only environments return false.
    bool RemoveEnvironmentValue(const std::string &key) const noexcept {
        if (key.empty() || !remove_) return false;
        try {
            return remove_(key);
        } catch (...) {
            return false;
        }
    }

    template<typename T>
    bool RemoveEnvironmentValue(TunnelEnvironmentKey<T> key) const {
        return RemoveEnvironmentValue(key.name);
    }

    std::optional<Models::TunnelSnapshotEnvironment> SnapshotEnvironment(const Models::TunnelStatus &status) const {
        const auto connection = EnvironmentValue<Models::ConnectionStatus>(ConnectionStatusKey);
        const auto count = EnvironmentValue<Models::DataCount>(DataCountKey);
        const auto error = EnvironmentValue<std::string>(LastErrorCodeKey);
        if (!connection && !count && !error) return std::nullopt;
        // A retained error may be the only remaining value after shutdown.
        Models::TunnelSnapshotEnvironment environment{};
        if (connection) {
            environment.connectionStatus = *connection;
        } else {
            using Status = Models::ConnectionStatus;
            switch (status.value) {
                case Models::TunnelStatus::active: environment.connectionStatus.value = Status::connected; break;
                case Models::TunnelStatus::activating: environment.connectionStatus.value = Status::connecting; break;
                case Models::TunnelStatus::deactivating: environment.connectionStatus.value = Status::disconnecting; break;
                default: environment.connectionStatus.value = Status::disconnected; break;
            }
        }
        if (count) environment.dataCount = *count;
        environment.lastErrorCode = error;
        return environment;
    }

private:
    Read read_;
    Remove remove_;
};
}
