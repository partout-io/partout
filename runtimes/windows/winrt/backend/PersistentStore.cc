// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStore.h"
#include <partout/Log.h>
#include <partout/Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <limits>
#include <utility>

namespace {
constexpr char ConnectionStatusKey[] = "connectionStatus";
constexpr char DataCountKey[] = "dataCount";
constexpr char LastErrorCodeKey[] = "lastErrorCode";

auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}

template<typename Values>
std::optional<std::string> ReadJson(const Values &values, const std::string &key) {
    const auto field = winrt::to_hstring(key);
    if (!values.HasKey(field)) return std::nullopt;
    return winrt::to_string(winrt::unbox_value<winrt::hstring>(values.Lookup(field)));
}

template<typename T, typename Values>
std::optional<T> ReadValue(const Values &values, const char *key) noexcept {
    try {
        const std::optional<std::string> json = ReadJson(values, key);
        if (!json) return std::nullopt;
        return Partout::Json::Parse(*json).Get<T>();
    } catch (...) {
        return std::nullopt;
    }
}

template<typename T>
void WriteValue(const Partout::PersistentStore &store, const char *key, const T &value) noexcept {
    try {
        store.SetEnvironmentValue(key, Partout::Json(value).Encode().c_str());
    } catch (...) {
        Partout::Log::AppendError("Partout: unable to encode tunnel state");
    }
}
}

namespace Partout {
PersistentStore::PersistentStore(std::string id) : id_(std::move(id)) {}

void PersistentStore::SetConnectionStatus(const Models::ConnectionStatus &status) const noexcept {
    WriteValue(*this, ConnectionStatusKey, status);
}

void PersistentStore::SetDataCount(uint64_t received, uint64_t sent) const noexcept {
    constexpr auto Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    if (received > Maximum || sent > Maximum) {
        SetEnvironmentValue(DataCountKey, nullptr);
        return;
    }
    const Models::DataCount count{static_cast<int64_t>(received), static_cast<int64_t>(sent)};
    WriteValue(*this, DataCountKey, count);
}

void PersistentStore::SetLastErrorCode(const char *code) const noexcept {
    if (!code) return;
    WriteValue(*this, LastErrorCodeKey, code);
}

std::optional<std::string> PersistentStore::ReadEnvironmentValue(
    const std::string &id, const std::string &key
) noexcept {
    if (id.empty() || key.empty()) return std::nullopt;
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = winrt::to_hstring(id);
        if (!containers.HasKey(name)) return std::nullopt;
        return ReadJson(containers.Lookup(name).Values(), key);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<Models::TunnelSnapshotEnvironment> PersistentStore::ReadSnapshotEnvironment(const std::string &id) noexcept {
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = winrt::to_hstring(id);
        if (!containers.HasKey(name)) return std::nullopt;
        const auto values = containers.Lookup(name).Values();
        const auto status = ReadValue<Models::ConnectionStatus>(values, ConnectionStatusKey);
        if (!status) return std::nullopt;
        Models::TunnelSnapshotEnvironment environment{};
        environment.connectionStatus = *status;
        environment.dataCount = ReadValue<Models::DataCount>(values, DataCountKey).value_or(Models::DataCount{});
        environment.lastErrorCode = ReadValue<std::string>(values, LastErrorCodeKey);
        return environment;
    } catch (...) {
        return std::nullopt;
    }
}

void PersistentStore::Clear(const std::string &id) noexcept {
    if (id.empty()) return;
    try {
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(id);
        if (!settings.Containers().HasKey(name)) return;
        settings.DeleteContainer(name);
        Log::AppendDebug("Partout::PersistentStore: cleared environment for %s", Log::Sensitive(id.c_str()));
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel state");
    }
}

void PersistentStore::SetEnvironmentValue(const char *key, const char *json) const noexcept {
    if (!key || !*key) return;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(id_);
        const auto field = winrt::to_hstring(key);
        if (!json) {
            const auto containers = settings.Containers();
            if (!containers.HasKey(name)) return;
            const auto values = containers.Lookup(name).Values();
            if (!values.HasKey(field)) return;
            values.Remove(field);
            Log::AppendDebug("Partout::PersistentStore: removed %s", key);
            return;
        }
        const auto container = settings.CreateContainer(name, ApplicationDataCreateDisposition::Always);
        const auto values = container.Values();
        try {
            values.Insert(field, winrt::box_value(winrt::to_hstring(json)));
        } catch (...) {
            // Discard stale data if Windows rejects the replacement.
            if (values.HasKey(field)) {
                values.Remove(field);
                Log::AppendDebug("Partout::PersistentStore: removed stale %s", key);
            }
            throw;
        }
        Log::AppendDebug("Partout::PersistentStore: wrote %s", key);
    } catch (...) {
        Log::AppendError("Partout: unable to update tunnel state");
    }
}
}
