// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStores.h"
#include <partout/Log.h>
#include <partout/models/TunnelSnapshot.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <utility>

namespace {
auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}

winrt::hstring SnapshotKey(const std::string &id) {
    return winrt::to_hstring("Partout.TunnelSnapshot." + id);
}
}

namespace Partout {
SnapshotStore::SnapshotStore(std::string id) : id_(std::move(id)) {
    // A previous plugin process may have exited without cleaning up.
    Clear();
}

SnapshotStore::~SnapshotStore() {
    Clear();
}

void SnapshotStore::Clear() const noexcept {
    try {
        const auto values = LocalSettings().Values();
        const auto key = SnapshotKey(id_);
        if (values.HasKey(key)) values.Remove(key);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel snapshot");
    }
}

void SnapshotStore::Report(const char *json) const noexcept {
    if (!json) return;
    try {
        const auto values = LocalSettings().Values();
        values.Insert(SnapshotKey(id_), winrt::box_value(winrt::to_hstring(json)));
    } catch (...) {
        Clear();
        Log::AppendError("Partout: unable to publish tunnel snapshot");
    }
}

std::optional<Models::TunnelSnapshotEnvironment> SnapshotStore::Read(const std::string &id) noexcept {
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

EnvironmentStore::EnvironmentStore(const std::string &id)
    : container_name_("Partout.TunnelEnvironment." + id) {
    Clear();
}

EnvironmentStore::~EnvironmentStore() {
    Clear();
}

void EnvironmentStore::Clear() const noexcept {
    try {
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(container_name_);
        if (settings.Containers().HasKey(name)) settings.DeleteContainer(name);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel environment");
    }
}

void EnvironmentStore::Set(const char *key, const char *json) const noexcept {
    if (!key || !*key) return;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(container_name_);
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
