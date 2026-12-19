// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <optional>
#include <string>

namespace Partout {
class PersistentStore final {
public:
    explicit PersistentStore(std::string id);
    PersistentStore(const PersistentStore &) = delete;
    PersistentStore &operator=(const PersistentStore &) = delete;

    static void Clear(const std::string &id) noexcept;
    void SetEnvironmentValue(const char *key, const char *json) const noexcept;
    static std::optional<std::string> ReadEnvironmentValue(
        const std::string &id, const std::string &key
    ) noexcept;

private:
    std::string id_;
};
}
