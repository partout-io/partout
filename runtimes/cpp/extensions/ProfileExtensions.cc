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

bool IsActiveInteractive(
    const Partout::Models::TaggedProfile &profile,
    const Partout::Models::TaggedModule &module
) {
    if (!Partout::Module::IsInteractive(module)) return false;
    const auto id = ModuleId(module);
    return id && IsActive(profile, *id);
}
}

using namespace Partout;

void Partout::Profile::ForEachTunnelModule(
    const Models::TunnelRemoteInfoWrapper &info,
    const std::function<void(const Models::TaggedModule &)> &apply
) {
    bool applied_remote_modules = false;
    for (const auto &profile_module : info.profile.modules) {
        const auto id = ModuleId(profile_module);
        if (!id || !IsActive(info.profile, *id)) continue;
        apply(profile_module);
        if (*id == info.originalModuleId && info.modules && !applied_remote_modules) {
            for (const auto &remote_module : *info.modules) {
                apply(remote_module);
            }
            applied_remote_modules = true;
        }
    }
}

bool Partout::Profile::HasActiveConnection(const Models::TaggedProfile &profile) {
    for (const auto &module : profile.modules) {
        if (!std::holds_alternative<Models::TaggedModuleOpenVpn>(module) &&
            !std::holds_alternative<Models::TaggedModuleWireGuard>(module)) continue;
        const auto id = ModuleId(module);
        if (id && IsActive(profile, *id)) return true;
    }
    return false;
}

bool Partout::Profile::IsInteractive(const Models::TaggedProfile &profile) {
    for (const auto &module : profile.modules) {
        if (IsActiveInteractive(profile, module)) return true;
    }
    return false;
}

std::vector<const Models::TaggedModule *> Partout::Profile::InteractiveModules(
    const Models::TaggedProfile &profile
) {
    std::vector<const Models::TaggedModule *> modules;
    for (const auto &module : profile.modules) {
        if (IsActiveInteractive(profile, module)) modules.push_back(&module);
    }
    return modules;
}

Models::TaggedProfile Partout::Profile::PrepareInteractive(
    const Models::TaggedProfile &profile, const CredentialPrompt &prompt
) {
    auto prepared = profile;
    for (auto &module : prepared.modules) {
        if (!IsActiveInteractive(profile, module)) continue;
        module = Module::PrepareInteractive(module, prompt);
    }
    return prepared;
}
