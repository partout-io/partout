// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Runtime.h>
#include <partout/PartoutError.h>
#include <partout/models/ABIEnvelope.h>
#include <partout/models/ModuleImportContextOpenVpn.h>
#include <partout.h>
#include <portable/common.h>
#include <memory>
#include <stdexcept>

namespace Partout::Runtime {
std::string Version() {
    return partout_version();
}

void Initialize(const InitializationOptions &options) {
    partout_init_args args{};
    args.log_level = static_cast<int>(options.log_level);
    args.logs_private_data = options.logs_private_data;
    args.logger_fn = options.logger_fn;
    args.logger_ctx = options.logger_ctx;
    partout_init(&args);
}

Models::TaggedProfile ImportProfile(
    const std::string &text,
    const std::optional<std::string> &name,
    const std::optional<std::string> &profile_id,
    const std::optional<std::string> &passphrase
) {
    try {
        std::string input = text;
        if (passphrase) {
            Models::ModuleImportContextOpenVpn context;
            context.passphrase = passphrase;
            const auto context_json = context.ToJson().Encode();
            std::unique_ptr<char, decltype(&pp_free)> module(
                partout_import_module(text.c_str(), context_json.c_str()), &pp_free
            );
            if (!module) throw PartoutError({Models::PartoutErrorCode::unhandled});
            input = PartoutError::DecodeEnvelope(module.get()).Encode();
        }
        std::unique_ptr<char, decltype(&pp_free)> json(
            partout_import_profile(input.c_str(), profile_id ? profile_id->c_str() : nullptr,
                                   name ? name->c_str() : nullptr), &pp_free
        );
        if (!json) throw PartoutError({Models::PartoutErrorCode::unhandled});
        return Models::TaggedProfile::FromJson(PartoutError::DecodeEnvelope(json.get()));
    } catch (const PartoutError &) {
        throw;
    } catch (...) {
        throw PartoutError::FromException(std::current_exception(), {Models::PartoutErrorCode::decoding});
    }
}

std::optional<std::string> WireGuardPublicKey(const std::string &private_key) {
    std::unique_ptr<char, decltype(&pp_free)> key(partout_wireguard_pubkey(private_key.c_str()), &pp_free);
    if (!key) return std::nullopt;
    return std::string(key.get());
}
}
