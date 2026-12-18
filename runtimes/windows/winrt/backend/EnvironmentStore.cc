// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "EnvironmentStore.h"
#include <partout/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>

namespace Partout {
EnvironmentStore::EnvironmentStore(const std::string &id)
    : container_name_("Partout.TunnelEnvironment." + id) {
    Clear();
}

EnvironmentStore::~EnvironmentStore() {
    Clear();
}

void EnvironmentStore::Clear() const noexcept {
    try {
        const auto settings = winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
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
        const auto settings = winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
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
