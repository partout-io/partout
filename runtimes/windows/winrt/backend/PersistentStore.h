// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <optional>
#include <string>

namespace Partout {
class PersistentStore final {
public:
    explicit PersistentStore(std::string id);
    ~PersistentStore();
    PersistentStore(const PersistentStore &) = delete;
    PersistentStore &operator=(const PersistentStore &) = delete;

    void SetEnvironmentValue(const char *key, const char *json) const noexcept;
    void ReportSnapshot(const char *json) const noexcept;
    static std::optional<Models::TunnelSnapshotEnvironment> ReadSnapshotEnvironment(const std::string &id) noexcept;

private:
    void Clear() const noexcept;
    void SetValue(const char *key, const char *json) const noexcept;
    std::string id_;
};
}
