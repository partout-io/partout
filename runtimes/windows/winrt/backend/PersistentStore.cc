// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStore.h"
#include <partout/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <utility>

namespace {
auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}

winrt::hstring ContainerName(const std::string &id) {
    return winrt::to_hstring("Partout." + id);
}
}

namespace Partout {
PersistentStore::PersistentStore(std::string id) : id_(std::move(id)) {}

std::optional<std::string> PersistentStore::ReadEnvironmentValue(
    const std::string &id, const std::string &key
) noexcept {
    if (id.empty() || key.empty()) return std::nullopt;
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = ContainerName(id);
        if (!containers.HasKey(name)) return std::nullopt;
        const auto values = containers.Lookup(name).Values();
        const auto field = winrt::to_hstring(key);
        if (!values.HasKey(field)) return std::nullopt;
        return winrt::to_string(winrt::unbox_value<winrt::hstring>(values.Lookup(field)));
    } catch (...) {
        return std::nullopt;
    }
}

void PersistentStore::Clear(const std::string &id) noexcept {
    if (id.empty()) return;
    try {
        const auto settings = LocalSettings();
        const auto name = ContainerName(id);
        if (!settings.Containers().HasKey(name)) return;
        settings.DeleteContainer(name);
        Log::AppendDebug("Partout::PersistentStore: cleared environment for %s", Log::Sensitive(id.c_str()));
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel state");
    }
}

void PersistentStore::SetEnvironmentValue(const char *key, const char *json) const noexcept {
    if (id_.empty() || !key || !*key) return;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = ContainerName(id_);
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
