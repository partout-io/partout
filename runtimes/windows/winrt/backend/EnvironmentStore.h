// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <string>

namespace Partout {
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
