// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <optional>
#include <string>

namespace Partout::WinRT {
class PersistentStore final {
public:
    PersistentStore(const std::string &prefix, const std::string &id);

    void Clear() const noexcept;
    bool SetEnvironmentValue(const char *key, const char *json) const noexcept;
    std::optional<std::string> ReadEnvironmentValue(const std::string &key) const noexcept;

private:
    std::string container_name_;
};
}
