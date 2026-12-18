// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "SnapshotStore.h"
#include <partout/Log.h>
#include <partout/models/TunnelSnapshot.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <utility>

namespace {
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
        const auto values = winrt::Windows::Storage::ApplicationData::Current().LocalSettings().Values();
        const auto key = SnapshotKey(id_);
        if (values.HasKey(key)) values.Remove(key);
    } catch (...) {
        Log::AppendError("Partout: unable to clear tunnel snapshot");
    }
}

void SnapshotStore::Report(const char *json) const noexcept {
    if (!json) return;
    try {
        const auto values = winrt::Windows::Storage::ApplicationData::Current().LocalSettings().Values();
        values.Insert(SnapshotKey(id_), winrt::box_value(winrt::to_hstring(json)));
    } catch (...) {
        Clear();
        Log::AppendError("Partout: unable to publish tunnel snapshot");
    }
}

std::optional<Models::TunnelSnapshotEnvironment> SnapshotStore::Read(const std::string &id) noexcept {
    try {
        const auto values = winrt::Windows::Storage::ApplicationData::Current().LocalSettings().Values();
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
}
