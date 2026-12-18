// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/TunnelSnapshotEnvironment.h>
#include <cstdint>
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
    void SetConnectionStatus(const Models::ConnectionStatus &status) const noexcept;
    void SetDataCount(uint64_t received, uint64_t sent) const noexcept;
    void SetLastErrorCode(const char *code) const noexcept;
    static std::optional<std::string> ReadEnvironmentValue(
        const std::string &id, const std::string &key
    ) noexcept;
    static std::optional<Models::TunnelSnapshotEnvironment> ReadSnapshotEnvironment(const std::string &id) noexcept;

private:
    void Clear() const noexcept;
    std::string id_;
};
}
