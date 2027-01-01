// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout/shared/Export.h>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <utility>
#include <limits>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

namespace Partout::JsonCodec {

// Keep JSON operations out of model translation units. Templates below only
// traverse typed containers or dispatch to a model's out-of-line codec.
PARTOUT_API void Object(nlohmann::json &json);
PARTOUT_API void Array(nlohmann::json &json);
PARTOUT_API void RequireObject(const nlohmann::json &json, const char *model);
PARTOUT_API void RequireConstant(const nlohmann::json &json, const char *key, const char *value);
PARTOUT_API const nlohmann::json &RequiredField(const nlohmann::json &json, const char *key);
PARTOUT_API const nlohmann::json *OptionalField(
    const nlohmann::json &json, const char *key, bool preserve_null = false
);
PARTOUT_API nlohmann::json &Field(nlohmann::json &json, const char *key);
PARTOUT_API nlohmann::json &Field(nlohmann::json &json, const std::string &key);
PARTOUT_API std::size_t ArraySize(const nlohmann::json &json);
PARTOUT_API const nlohmann::json &ArrayAt(const nlohmann::json &json, std::size_t index);
PARTOUT_API nlohmann::json &Append(nlohmann::json &json);
PARTOUT_API const nlohmann::json::object_t &Members(const nlohmann::json &json);
PARTOUT_API std::string Discriminator(const nlohmann::json &json, const char *key);
[[noreturn]] PARTOUT_API void UnknownDiscriminator(const nlohmann::json &json, const std::string &value);
PARTOUT_API std::int64_t ReadSigned(const nlohmann::json &json, int digits);
PARTOUT_API std::uint64_t ReadUnsigned(const nlohmann::json &json, int digits);
PARTOUT_API void Read(const nlohmann::json &json, std::string &value);
PARTOUT_API void Read(const nlohmann::json &json, bool &value);
PARTOUT_API void Read(const nlohmann::json &json, double &value);
PARTOUT_API void Write(nlohmann::json &json, const std::string &value);
PARTOUT_API void Write(nlohmann::json &json, const char *value);
PARTOUT_API void Write(nlohmann::json &json, bool value);
PARTOUT_API void Write(nlohmann::json &json, std::nullptr_t value);
PARTOUT_API void Write(nlohmann::json &json, std::int64_t value);
PARTOUT_API void Write(nlohmann::json &json, std::uint64_t value);
PARTOUT_API void Write(nlohmann::json &json, double value);

template<typename T> void Read(const nlohmann::json &json, T &value);
template<typename T> void Read(const nlohmann::json &json, std::vector<T> &value);
template<typename T> void Read(const nlohmann::json &json, std::map<std::string, T> &value);
template<typename T> void Write(nlohmann::json &json, const T &value);
template<typename T> void Write(nlohmann::json &json, const std::vector<T> &value);
template<typename T> void Write(nlohmann::json &json, const std::map<std::string, T> &value);

template<typename T> void Read(const nlohmann::json &json, T &value) {
    if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
        if constexpr (std::is_signed_v<T>) {
            value = static_cast<T>(ReadSigned(json, std::numeric_limits<T>::digits));
        } else {
            value = static_cast<T>(ReadUnsigned(json, std::numeric_limits<T>::digits));
        }
    } else {
        nlohmann::adl_serializer<T>::from_json(json, value);
    }
}

template<typename T> void Read(const nlohmann::json &json, std::vector<T> &value) {
    const auto count = ArraySize(json);
    std::vector<T> parsed;
    parsed.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        T element{};
        Read(ArrayAt(json, index), element);
        parsed.push_back(std::move(element));
    }
    value = std::move(parsed);
}

template<typename T> void Read(const nlohmann::json &json, std::map<std::string, T> &value) {
    std::map<std::string, T> parsed;
    for (const auto &entry : Members(json)) {
        T element{};
        Read(entry.second, element);
        parsed.emplace(entry.first, std::move(element));
    }
    value = std::move(parsed);
}

template<typename T> void Write(nlohmann::json &json, const T &value) {
    if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
        if constexpr (std::is_signed_v<T>) {
            Write(json, static_cast<std::int64_t>(value));
        } else {
            Write(json, static_cast<std::uint64_t>(value));
        }
    } else if constexpr (std::is_same_v<std::decay_t<T>, const char *> ||
                         std::is_same_v<std::decay_t<T>, char *>) {
        Write(json, static_cast<const char *>(value));
    } else {
        nlohmann::adl_serializer<T>::to_json(json, value);
    }
}

template<typename T> void Write(nlohmann::json &json, const std::vector<T> &value) {
    Array(json);
    for (const auto &element : value) Write(Append(json), static_cast<const T &>(element));
}

template<typename T> void Write(nlohmann::json &json, const std::map<std::string, T> &value) {
    Object(json);
    for (const auto &entry : value) Write(Field(json, entry.first), entry.second);
}

template<typename T> void WriteField(nlohmann::json &json, const char *key, const T &value) {
    Write(Field(json, key), value);
}

} // namespace Partout::JsonCodec
