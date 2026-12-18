// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/Json.h>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace Partout {
class TunnelEnvironmentReader final {
public:
    using Read = std::function<std::optional<std::string>(const std::string &)>;

    explicit TunnelEnvironmentReader(Read read) : read_(std::move(read)) {}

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

private:
    Read read_;
};
}
