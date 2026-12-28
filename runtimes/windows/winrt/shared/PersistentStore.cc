// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "PersistentStore.h"
#include "Helpers.h"
#include <partout/shared/Log.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>

namespace {
auto SelectionKey(const std::string &prefix) {
    return winrt::to_hstring(prefix + ".selectedProfileId");
}

auto LocalSettings() {
    return winrt::Windows::Storage::ApplicationData::Current().LocalSettings();
}
}

namespace Partout::WinRT {
PersistentStore::PersistentStore(const std::string &prefix, const std::string &id) {
    if (prefix.empty() || id.empty()) return;
    container_name_ = prefix + "." + id;
}

std::optional<std::string> PersistentStore::SelectedProfileId(const std::string &prefix) {
    const auto value = LocalSettings().Values().TryLookup(SelectionKey(prefix));
    if (!value) return {};
    return winrt::to_string(winrt::unbox_value<winrt::hstring>(value));
}

void PersistentStore::SetSelectedProfileId(const std::string &prefix, const std::optional<std::string> &id) {
    const auto values = LocalSettings().Values();
    const auto key = SelectionKey(prefix);
    if (id) values.Insert(key, winrt::box_value(winrt::to_hstring(*id)));
    else if (values.HasKey(key)) values.Remove(key);
}

std::optional<std::string> PersistentStore::ReadEnvironmentValue(const std::string &key) const noexcept {
    if (container_name_.empty() || key.empty()) return std::nullopt;
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = winrt::to_hstring(container_name_);
        if (!containers.HasKey(name)) return std::nullopt;
        const auto values = containers.Lookup(name).Values();
        const auto field = winrt::to_hstring(key);
        if (!values.HasKey(field)) return std::nullopt;
        return winrt::to_string(winrt::unbox_value<winrt::hstring>(values.Lookup(field)));
    } catch (...) {
        return std::nullopt;
    }
}

TunnelEnvironment PersistentStore::Environment() const {
    return TunnelEnvironment(
        [store = *this](const std::string &key) {
            const Apartment apartment(true);
            return store.ReadEnvironmentValue(key);
        },
        [store = *this](const std::string &key) {
            const Apartment apartment(true);
            return store.SetEnvironmentValue(key.c_str(), nullptr);
        }
    );
}

void PersistentStore::Clear() const noexcept {
    if (container_name_.empty()) return;
    try {
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(container_name_);
        if (!settings.Containers().HasKey(name)) return;
        settings.DeleteContainer(name);
        Log::AppendDebug("Partout::PersistentStore: cleared environment for %s", Log::Sensitive(container_name_.c_str()));
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel state");
    }
}

bool PersistentStore::SetEnvironmentValue(const char *key, const char *json) const noexcept {
    if (container_name_.empty() || !key || !*key) return false;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(container_name_);
        const auto field = winrt::to_hstring(key);
        if (!json) {
            const auto containers = settings.Containers();
            if (!containers.HasKey(name)) return true;
            const auto values = containers.Lookup(name).Values();
            if (!values.HasKey(field)) return true;
            values.Remove(field);
            Log::AppendDebug("Partout::PersistentStore: removed %s", key);
            return true;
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
        return true;
    } catch (...) {
        Log::AppendError("Partout: unable to update tunnel state");
        return false;
    }
}
}
