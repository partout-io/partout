// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/shared/JsonCodec.h>
#include <cmath>
#include <stdexcept>

namespace {
double ReadInteger(const nlohmann::json &json, double lower, double upper) {
    if (!json.is_number_float()) throw std::invalid_argument("Expected a JSON integer");
    const auto value = json.get<double>();
    if (!std::isfinite(value) || value != std::floor(value) || value < lower || value >= upper)
        throw std::invalid_argument("JSON number is not a representable integer");
    return value;
}
}

void Partout::JsonCodec::Object(nlohmann::json &json) {
    json = nlohmann::json::object();
}

void Partout::JsonCodec::Array(nlohmann::json &json) {
    json = nlohmann::json::array();
}

void Partout::JsonCodec::RequireObject(const nlohmann::json &json, const char *model) {
    if (!json.is_object()) throw std::invalid_argument(std::string("Expected ") + model + " object");
}

void Partout::JsonCodec::RequireConstant(
    const nlohmann::json &json, const char *key, const char *value
) {
    if (json.at(key) != value) throw std::invalid_argument(std::string("Invalid constant field ") + key);
}

const nlohmann::json &Partout::JsonCodec::RequiredField(const nlohmann::json &json, const char *key) {
    return json.at(key);
}

const nlohmann::json *Partout::JsonCodec::OptionalField(
    const nlohmann::json &json, const char *key, bool preserve_null
) {
    const auto found = json.find(key);
    if (found == json.end() || (!preserve_null && found->is_null())) return nullptr;
    return &*found;
}

nlohmann::json &Partout::JsonCodec::Field(nlohmann::json &json, const char *key) {
    return json[key];
}

nlohmann::json &Partout::JsonCodec::Field(nlohmann::json &json, const std::string &key) {
    return json[key];
}

std::size_t Partout::JsonCodec::ArraySize(const nlohmann::json &json) {
    if (!json.is_array()) throw nlohmann::json::type_error::create(302, "Expected JSON array", &json);
    return json.size();
}

const nlohmann::json &Partout::JsonCodec::ArrayAt(const nlohmann::json &json, std::size_t index) {
    return json.at(index);
}

nlohmann::json &Partout::JsonCodec::Append(nlohmann::json &json) {
    json.push_back(nullptr);
    return json.back();
}

const nlohmann::json::object_t &Partout::JsonCodec::Members(const nlohmann::json &json) {
    return json.get_ref<const nlohmann::json::object_t &>();
}

std::string Partout::JsonCodec::Discriminator(const nlohmann::json &json, const char *key) {
    if (!json.contains(key)) {
        throw nlohmann::json::type_error::create(
            302, std::string("Discriminator property '") + key + "' not found in JSON", &json
        );
    }
    return json.at(key).get<std::string>();
}

void Partout::JsonCodec::UnknownDiscriminator(const nlohmann::json &json, const std::string &value) {
    throw nlohmann::json::type_error::create(302, "Unknown discriminator value: " + value, &json);
}

std::int64_t Partout::JsonCodec::ReadSigned(const nlohmann::json &json, int digits) {
    const auto maximum = std::numeric_limits<std::int64_t>::max() >> (63 - digits);
    const auto minimum = -maximum - 1;
    if (json.is_number_unsigned()) {
        const auto value = json.get<std::uint64_t>();
        if (value > static_cast<std::uint64_t>(maximum)) throw std::invalid_argument("JSON integer is out of range");
        return static_cast<std::int64_t>(value);
    }
    if (json.is_number_integer()) {
        const auto value = json.get<std::int64_t>();
        if (value < minimum || value > maximum) throw std::invalid_argument("JSON integer is out of range");
        return value;
    }
    const auto upper = std::ldexp(1.0, digits);
    return static_cast<std::int64_t>(ReadInteger(json, -upper, upper));
}

std::uint64_t Partout::JsonCodec::ReadUnsigned(const nlohmann::json &json, int digits) {
    const auto maximum = std::numeric_limits<std::uint64_t>::max() >> (64 - digits);
    if (json.is_number_unsigned()) {
        const auto value = json.get<std::uint64_t>();
        if (value > maximum) throw std::invalid_argument("JSON integer is out of range");
        return value;
    }
    if (json.is_number_integer()) {
        const auto value = json.get<std::int64_t>();
        if (value < 0 || static_cast<std::uint64_t>(value) > maximum)
            throw std::invalid_argument("JSON integer is out of range");
        return static_cast<std::uint64_t>(value);
    }
    return static_cast<std::uint64_t>(ReadInteger(json, 0.0, std::ldexp(1.0, digits)));
}

void Partout::JsonCodec::Read(const nlohmann::json &json, std::string &value) {
    json.get_to(value);
}

void Partout::JsonCodec::Read(const nlohmann::json &json, bool &value) {
    json.get_to(value);
}

void Partout::JsonCodec::Read(const nlohmann::json &json, double &value) {
    json.get_to(value);
}

void Partout::JsonCodec::Write(nlohmann::json &json, const std::string &value) {
    json = value;
}

void Partout::JsonCodec::Write(nlohmann::json &json, const char *value) {
    json = value;
}

void Partout::JsonCodec::Write(nlohmann::json &json, bool value) {
    json = value;
}

void Partout::JsonCodec::Write(nlohmann::json &json, std::nullptr_t) {
    json = nullptr;
}

void Partout::JsonCodec::Write(nlohmann::json &json, std::int64_t value) {
    json = value;
}

void Partout::JsonCodec::Write(nlohmann::json &json, std::uint64_t value) {
    json = value;
}

void Partout::JsonCodec::Write(nlohmann::json &json, double value) {
    json = value;
}
