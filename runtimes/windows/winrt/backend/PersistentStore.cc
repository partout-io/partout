// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStore.h"
#include <partout/Log.h>
#include <partout/models/TunnelSnapshot.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <utility>

namespace {
auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}

winrt::hstring EnvironmentContainer(const std::string &id) {
    return winrt::to_hstring("Partout.TunnelEnvironment." + id);
}

winrt::hstring SnapshotKey(const std::string &id) {
    return winrt::to_hstring("Partout.TunnelSnapshot." + id);
}
}

namespace Partout {
PersistentStore::PersistentStore(std::string id) : id_(std::move(id)) {
    // A previous plugin process may have exited without cleaning up.
    ClearSnapshot();
    ClearEnvironment();
}

PersistentStore::~PersistentStore() {
    ClearSnapshot();
    ClearEnvironment();
}

void PersistentStore::ClearSnapshot() const noexcept {
    try {
        const auto values = LocalSettings().Values();
        const auto key = SnapshotKey(id_);
        if (values.HasKey(key)) values.Remove(key);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel snapshot");
    }
}

void PersistentStore::ReportSnapshot(const char *json) const noexcept {
    if (!json) return;
    try {
        const auto values = LocalSettings().Values();
        values.Insert(SnapshotKey(id_), winrt::box_value(winrt::to_hstring(json)));
    } catch (...) {
        ClearSnapshot();
        Log::AppendError("Partout: unable to publish tunnel snapshot");
    }
}

std::optional<Models::TunnelSnapshotEnvironment> PersistentStore::ReadSnapshotEnvironment(const std::string &id) noexcept {
    try {
        const auto values = LocalSettings().Values();
        const auto key = SnapshotKey(id);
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

void PersistentStore::ClearEnvironment() const noexcept {
    try {
        const auto settings = LocalSettings();
        const auto name = EnvironmentContainer(id_);
        if (settings.Containers().HasKey(name)) settings.DeleteContainer(name);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel environment");
    }
}

void PersistentStore::SetEnvironmentValue(const char *key, const char *json) const noexcept {
    if (!key || !*key) return;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = EnvironmentContainer(id_);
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
            // A rejected replacement must not leave the previous server's configuration visible.
            if (values.HasKey(field)) values.Remove(field);
            throw;
        }
    } catch (...) {
        Log::AppendError("Partout: unable to update tunnel environment");
    }
}
}
