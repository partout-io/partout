// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <optional>
#include <partout/shared/TunnelEnvironment.h>
#include <string>

namespace Partout::WinRT {
class PersistentStore final {
public:
    PersistentStore(const std::string &prefix, const std::string &id);

    static std::optional<std::string> SelectedProfileId(const std::string &prefix);
    static void SetSelectedProfileId(const std::string &prefix, const std::optional<std::string> &id);

    TunnelEnvironment Environment() const;
    void Clear() const noexcept;
    bool SetEnvironmentValue(const char *key, const char *json) const noexcept;
    std::optional<std::string> ReadEnvironmentValue(const std::string &key) const noexcept;

private:
    std::string container_name_;
};
}
