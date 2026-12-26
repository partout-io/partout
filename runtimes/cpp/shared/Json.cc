// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/shared/Json.h>

using Partout::Json;

Json::Json() = default;

Json::~Json() = default;

Json::Json(const Json &value) = default;

Json::Json(Json &&value) noexcept = default;

Json &Json::operator=(const Json &value) = default;

Json &Json::operator=(Json &&value) noexcept = default;

Json::Json(nlohmann::json value) : value_(std::move(value)) {}

Json::Json(std::initializer_list<std::pair<const std::string, Json>> members) {
    value_ = nlohmann::json::object();
    for (const auto &member : members) value_[member.first] = member.second.value_;
}

Json Json::Parse(const std::string &text) {
    return TranslateErrors([&] {
        return Json(nlohmann::json::parse(text));
    });
}

Json Json::Array() {
    return Json(nlohmann::json::array());
}

std::string Json::Encode() const {
    return TranslateErrors([&] {
        return value_.dump();
    });
}

bool Json::IsNull() const {
    return value_.is_null();
}

bool Json::IsObject() const {
    return value_.is_object();
}

bool Json::IsArray() const {
    return value_.is_array();
}

bool Json::IsString() const {
    return value_.is_string();
}

bool Json::IsNumber() const {
    return value_.is_number();
}

bool Json::IsPrimitive() const {
    return value_.is_primitive();
}

std::size_t Json::Size() const {
    return value_.size();
}

Json Json::At(const std::string &key) const {
    return TranslateErrors([&] {
        return Json(value_.at(key));
    });
}

std::optional<Json> Json::Find(const std::string &key) const {
    const auto found = value_.find(key);
    if (found == value_.end()) return std::nullopt;
    return Json(*found);
}

void Json::Set(const std::string &key, const Json &value) {
    TranslateErrors([&] {
        value_[key] = value.value_;
    });
}

void Json::Append(const Json &value) {
    TranslateErrors([&] {
        value_.push_back(value.value_);
    });
}

void Json::Merge(const Json &value) {
    TranslateErrors([&] {
        value_.update(value.value_);
    });
}

std::vector<Json> Json::Elements() const {
    if (!IsArray()) throw Error("Expected JSON array");
    std::vector<Json> result;
    result.reserve(value_.size());
    for (const auto &value : value_) result.push_back(Json(value));
    return result;
}

std::map<std::string, Json> Json::Members() const {
    if (!IsObject()) throw Error("Expected JSON object");
    std::map<std::string, Json> result;
    for (const auto &entry : value_.items()) result.emplace(entry.key(), Json(entry.value()));
    return result;
}

bool Json::operator==(const Json &other) const {
    return value_ == other.value_;
}

bool Json::operator!=(const Json &other) const {
    return !(*this == other);
}

void Partout::to_json(nlohmann::json &json, const Json &value) {
    json = value.value_;
}

void Partout::from_json(const nlohmann::json &json, Json &value) {
    value.value_ = json;
}
