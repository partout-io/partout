// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#include <partout/extensions/ProfileExtensions.h>
#include <algorithm>
#include <type_traits>

namespace {
std::optional<std::string> ModuleId(const Partout::Models::TaggedModule &module) {
    return std::visit([](const auto &tagged) -> std::optional<std::string> {
        using Tagged = std::decay_t<decltype(tagged)>;
        if constexpr (std::is_same_v<Tagged, Partout::Models::TaggedModuleCustom>) {
            const Partout::Json &json = tagged.value.json;
            const auto id = json.Find("id");
            if (!id || !id->IsString()) return std::nullopt;
            return id->Get<std::string>();
        } else {
            return tagged.value.id;
        }
    }, module);
}

bool IsActive(const Partout::Models::TaggedProfile &profile, const std::string &id) {
    const auto &active = profile.activeModulesIds;
    return std::find(active.begin(), active.end(), id) != active.end();
}
}

using namespace Partout;

void Partout::Profile::ForEachTunnelModule(
    const Models::TunnelRemoteInfoWrapper &info,
    const std::function<void(const Models::TaggedModule &)> &apply
) {
    bool inserted = false;
    for (const auto &module : info.profile.modules) {
        const auto id = ModuleId(module);
        if (!id || !IsActive(info.profile, *id)) continue;
        apply(module);
        if (inserted || !info.modules || *id != info.originalModuleId) continue;
        for (const auto &remote : *info.modules) apply(remote);
        inserted = true;
    }
}

Models::TaggedProfile Partout::Profile::PrepareInteractive(
    const Models::TaggedProfile &profile, const CredentialPrompt &prompt
) {
    auto prepared = profile;
    for (auto &module : prepared.modules) {
        const auto id = ModuleId(module);
        if (!id || !IsActive(profile, *id)) continue;
        module = Module::PrepareInteractive(module, prompt);
    }
    return prepared;
}
