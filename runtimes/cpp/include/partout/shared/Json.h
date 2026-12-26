// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout/shared/JsonCodec.h>
#include <map>
#include <vector>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <utility>

namespace Partout {

// Application-facing JSON value. The backend and its exceptions stay behind this API.
class Json final {
    template<typename Operation>
    static auto TranslateErrors(Operation operation) -> decltype(operation()) {
        try {
            return operation();
        } catch (const nlohmann::json::exception &error) {
            throw Error(error.what());
        }
    }
public:
    class Error final : public std::runtime_error {
    public:
        using std::runtime_error::runtime_error;
    };
    PARTOUT_API Json();
    PARTOUT_API ~Json();
    PARTOUT_API Json(const Json &value);
    PARTOUT_API Json(Json &&value) noexcept;
    PARTOUT_API Json &operator=(const Json &value);
    PARTOUT_API Json &operator=(Json &&value) noexcept;
    template<typename T, std::enable_if_t<!std::is_same_v<std::decay_t<T>, nlohmann::json>, int> = 0>
    Json(const T &value) {
        TranslateErrors([&] {
            JsonCodec::Write(value_, value);
        });
    }
    PARTOUT_API Json(std::initializer_list<std::pair<const std::string, Json>> members);
    PARTOUT_API static Json Parse(const std::string &text);
    PARTOUT_API static Json Array();
    PARTOUT_API std::string Encode() const;
    template<typename T> T Get() const;
    PARTOUT_API bool IsNull() const;
    PARTOUT_API bool IsObject() const;
    PARTOUT_API bool IsArray() const;
    PARTOUT_API bool IsString() const;
    PARTOUT_API bool IsNumber() const;
    PARTOUT_API bool IsPrimitive() const;
    PARTOUT_API std::size_t Size() const;
    PARTOUT_API Json At(const std::string &key) const;
    PARTOUT_API std::optional<Json> Find(const std::string &key) const;
    template<typename T> T Value(const std::string &key, const T &fallback) const {
        if (!IsObject()) throw Error("Expected JSON object");
        const auto found = Find(key);
        return found ? found->Get<T>() : fallback;
    }
    PARTOUT_API void Set(const std::string &key, const Json &value);
    PARTOUT_API void Append(const Json &value);
    PARTOUT_API void Merge(const Json &value);
    PARTOUT_API std::vector<Json> Elements() const;
    PARTOUT_API std::map<std::string, Json> Members() const;
    PARTOUT_API bool operator==(const Json &other) const;
    PARTOUT_API bool operator!=(const Json &other) const;
private:
    PARTOUT_API explicit Json(nlohmann::json value);
    nlohmann::json value_;
    friend void to_json(nlohmann::json &json, const Json &value);
    friend void from_json(const nlohmann::json &json, Json &value);
};

PARTOUT_API void to_json(nlohmann::json &json, const Json &value);
PARTOUT_API void from_json(const nlohmann::json &json, Json &value);

namespace Models {

// C ABI string enums arrive as unquoted tokens, rather than JSON documents.
// Keep invalid input and decoding failures inside the noexcept callback boundary.
template <typename T> std::optional<T> TryReadStringEnum(const char *token) noexcept {
    if (!token) return std::nullopt;
    try {
        return T::FromJson(Json(token));
    } catch (...) {
        return std::nullopt;
    }
}

// Keep the checked conversion entry point available to model consumers.
template <typename T> void ReadJsonValue(const nlohmann::json &json, T &value) {
    JsonCodec::Read(json, value);
}

} // namespace Models

template<typename T> T Json::Get() const {
    return TranslateErrors([&] {
        T result{};
        Models::ReadJsonValue(value_, result);
        return result;
    });
}

namespace Models {

template <typename T>
bool ValidateModel(const T &value, std::stringstream &errors, const std::string &path) {
    return value.Validate(errors, path);
}

template <typename... T>
bool ValidateModel(const std::variant<T...> &value, std::stringstream &errors,
                   const std::string &path) {
    return std::visit(
        [&](const auto &model) {
            return ValidateModel(model, errors, path);
        },
        value);
}

} // namespace Partout::Models

} // namespace Partout
