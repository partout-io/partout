// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout/Export.h>
#include <partout/models/TaggedProfile.h>
#include <partout/models/ModuleImportContext.h>
#include <optional>
#include <cstdint>
#include <string>

namespace Partout::Runtime {
inline constexpr char DefaultEnvironmentPrefix[] = "Partout";

PARTOUT_RUNTIME_API std::string Version();

enum class CryptoBackend { Default, OpenSSL, MbedTLS, Native };

struct DaemonOptions final {
    bool starts_immediately = false;
    bool cancels_unrecoverable = false;
    // Absent selects the system temporary directory; the runtime copies storage.
    std::optional<std::string> cache_dir;
    std::uint64_t min_data_count_delta = 0;
    CryptoBackend crypto = CryptoBackend::Default;
};

// Throws PartoutError for ABI failures, preserving the structured payload.
// Malformed responses throw PartoutError(decoding); what() never contains configuration data.
PARTOUT_RUNTIME_API Models::TaggedProfile ImportProfile(
    const std::string &text,
    const std::optional<std::string> &name = std::nullopt,
    const std::optional<std::string> &profile_id = std::nullopt,
    const std::optional<Models::ModuleImportContext> &context = std::nullopt
);

// Both import methods accept protocol options, including OpenVPN passphrases, through the context.
PARTOUT_RUNTIME_API Models::TaggedModule ImportModule(
    const std::string &text,
    const std::optional<Models::ModuleImportContext> &context = std::nullopt
);

// Base64 input/output. Returns nullopt for invalid keys or unavailable WireGuard.
PARTOUT_RUNTIME_API std::optional<std::string> WireGuardPublicKey(const std::string &private_key);
}
