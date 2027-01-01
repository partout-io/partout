// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/shared/TunnelEnvironment.h>
#include <optional>
#include <string>

namespace Partout::WinRT {
class PersistentStore final {
public:
    explicit PersistentStore(std::string prefix);

    std::optional<std::string> ReadValue(const std::string &key) const;
    void SetValue(const std::string &key, const std::optional<std::string> &value) const;

    TunnelEnvironment Environment(const std::string &id) const;
    void Clear(const std::string &id) const noexcept;
    bool SetEnvironmentValue(const std::string &id, const char *key, const char *json) const noexcept;

private:
    std::optional<std::string> ReadEnvironmentValue(const std::string &id, const std::string &key) const noexcept;

    std::string prefix_;
};
}
