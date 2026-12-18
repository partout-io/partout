// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <optional>
#include <string>

namespace Partout {
class SnapshotStore final {
public:
    explicit SnapshotStore(std::string id);
    ~SnapshotStore();
    SnapshotStore(const SnapshotStore &) = delete;
    SnapshotStore &operator=(const SnapshotStore &) = delete;

    void Report(const char *json) const noexcept;
    static std::optional<Models::TunnelSnapshotEnvironment> Read(const std::string &id) noexcept;

private:
    void Clear() const noexcept;
    std::string id_;
};

class EnvironmentStore final {
public:
    explicit EnvironmentStore(const std::string &id);
    ~EnvironmentStore();
    EnvironmentStore(const EnvironmentStore &) = delete;
    EnvironmentStore &operator=(const EnvironmentStore &) = delete;

    void Set(const char *key, const char *json) const noexcept;

private:
    void Clear() const noexcept;
    std::string container_name_;
};
}
