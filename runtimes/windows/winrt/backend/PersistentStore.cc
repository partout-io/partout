// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStore.h"
#include <partout/Log.h>
#include <partout/models/TunnelSnapshot.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <cstring>
#include <utility>

namespace {
constexpr char SnapshotKey[] = "snapshot";

auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}
}

namespace Partout {
PersistentStore::PersistentStore(std::string id) : id_(std::move(id)) {
    // A previous plugin process may have exited without cleaning up.
    Clear();
}

PersistentStore::~PersistentStore() {
    Clear();
}

void PersistentStore::SetEnvironmentValue(const char *key, const char *json) const noexcept {
    if (!key || !*key || std::strcmp(key, SnapshotKey) == 0) return;
    SetValue(key, json);
}

void PersistentStore::ReportSnapshot(const char *json) const noexcept {
    if (!json) return;
    SetValue(SnapshotKey, json);
}

std::optional<Models::TunnelSnapshotEnvironment> PersistentStore::ReadSnapshotEnvironment(const std::string &id) noexcept {
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = winrt::to_hstring(id);
        if (!containers.HasKey(name)) return std::nullopt;
        const auto values = containers.Lookup(name).Values();
        const auto key = winrt::to_hstring(SnapshotKey);
        if (!values.HasKey(key)) return std::nullopt;
        const auto json = winrt::unbox_value<winrt::hstring>(values.Lookup(key));
        auto snapshot = Models::TunnelSnapshot::FromJson(Json::Parse(winrt::to_string(json)));
        if (snapshot.id != id) return std::nullopt;
        return std::move(snapshot.environment);
    } catch (...) {
        // The plugin can remove the value between HasKey and Lookup.
        return std::nullopt;
    }
}

void PersistentStore::Clear() const noexcept {
    try {
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(id_);
        if (settings.Containers().HasKey(name)) settings.DeleteContainer(name);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel state");
    }
}

void PersistentStore::SetValue(const char *key, const char *json) const noexcept {
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(id_);
        const auto field = winrt::to_hstring(key);
        if (!json) {
            const auto containers = settings.Containers();
            if (!containers.HasKey(name)) return;
            const auto values = containers.Lookup(name).Values();
            if (values.HasKey(field)) values.Remove(field);
            return;
        }
        const auto container = settings.CreateContainer(name, ApplicationDataCreateDisposition::Always);
        const auto values = container.Values();
        try {
            values.Insert(field, winrt::box_value(winrt::to_hstring(json)));
        } catch (...) {
            // Discard stale data if Windows rejects the replacement.
            if (values.HasKey(field)) values.Remove(field);
            throw;
        }
    } catch (...) {
        Log::AppendError("Partout: unable to update tunnel state");
    }
}
}
