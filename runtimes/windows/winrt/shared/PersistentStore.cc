// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/winrt/PersistentStore.h>
#include "Helpers.h"
#include <partout/shared/Log.h>
#include <partout/shared/PartoutError.h>
#include <utility>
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
PersistentStore::PersistentStore(std::string prefix) : prefix_(std::move(prefix)) {
    if (prefix_.empty()) throw PartoutError({Models::PartoutErrorCode::invalidValue});
}

std::optional<std::string> PersistentStore::SelectedProfileId() const {
    const auto value = LocalSettings().Values().TryLookup(SelectionKey(prefix_));
    if (!value) return {};
    return winrt::to_string(winrt::unbox_value<winrt::hstring>(value));
}

void PersistentStore::SetSelectedProfileId(const std::optional<std::string> &id) const {
    const auto values = LocalSettings().Values();
    const auto key = SelectionKey(prefix_);
    if (id) values.Insert(key, winrt::box_value(winrt::to_hstring(*id)));
    else if (values.HasKey(key)) values.Remove(key);
}

std::optional<std::string> PersistentStore::ReadEnvironmentValue(
    const std::string &id, const std::string &key
) const noexcept {
    if (id.empty() || key.empty()) return std::nullopt;
    try {
        const auto containers = LocalSettings().Containers();
        const auto name = winrt::to_hstring(prefix_ + "." + id);
        if (!containers.HasKey(name)) return std::nullopt;
        const auto values = containers.Lookup(name).Values();
        const auto field = winrt::to_hstring(key);
        if (!values.HasKey(field)) return std::nullopt;
        return winrt::to_string(winrt::unbox_value<winrt::hstring>(values.Lookup(field)));
    } catch (...) {
        return std::nullopt;
    }
}

TunnelEnvironment PersistentStore::Environment(const std::string &id) const {
    return TunnelEnvironment(
        [store = *this, id](const std::string &key) {
            const Apartment apartment(true);
            return store.ReadEnvironmentValue(id, key);
        },
        [store = *this, id](const std::string &key) {
            const Apartment apartment(true);
            return store.SetEnvironmentValue(id, key.c_str(), nullptr);
        }
    );
}

void PersistentStore::Clear(const std::string &id) const noexcept {
    if (id.empty()) return;
    try {
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(prefix_ + "." + id);
        if (!settings.Containers().HasKey(name)) return;
        settings.DeleteContainer(name);
        Log::AppendDebug("Partout::PersistentStore: cleared environment for %s", Log::Sensitive(id.c_str()));
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel state");
    }
}

bool PersistentStore::SetEnvironmentValue(const std::string &id, const char *key, const char *json) const noexcept {
    if (id.empty() || !key || !*key) return false;
    try {
        using winrt::Windows::Storage::ApplicationDataCreateDisposition;
        const auto settings = LocalSettings();
        const auto name = winrt::to_hstring(prefix_ + "." + id);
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
