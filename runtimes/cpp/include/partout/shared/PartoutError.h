// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout/models/PartoutErrorPair.h>
#include <partout/models/ParseErrorInfo.h>
#include <partout/models/OpenVPNErrorCode.h>
#include <partout/models/WireGuardErrorCode.h>
#include <exception>
#include <stdexcept>

namespace Partout {
class PARTOUT_RUNTIME_TYPE PartoutError final : public std::runtime_error {
public:
    std::exception_ptr reason;

    PARTOUT_RUNTIME_API explicit PartoutError(
        Models::PartoutErrorCode code, std::optional<Models::ParseErrorInfo> parse_info = {},
        std::exception_ptr reason = {}
    );
    PARTOUT_RUNTIME_API static PartoutError FromException(
        std::exception_ptr reason, Models::PartoutErrorCode fallback = {Models::PartoutErrorCode::unhandled}
    );
    static PartoutError FromCurrentException(
        Models::PartoutErrorCode fallback = {Models::PartoutErrorCode::unhandled}
    ) {
        return FromException(std::current_exception(), fallback);
    }

    PARTOUT_RUNTIME_API Models::PartoutErrorCode Code() const;
    PARTOUT_RUNTIME_API static PartoutError FromPair(const Models::PartoutErrorPair &pair);
    PARTOUT_RUNTIME_API std::optional<Models::ParseErrorInfo> ParseInfo() const;
    PARTOUT_RUNTIME_API Models::PartoutErrorPair ErrorPair() const;
    PARTOUT_RUNTIME_API bool RequiresPassphrase() const;
    PARTOUT_RUNTIME_API std::optional<Models::OpenVPNErrorCode> OpenVPNCode() const;
    PARTOUT_RUNTIME_API std::optional<Models::WireGuardErrorCode> WireGuardCode() const;
    PARTOUT_RUNTIME_API static Json DecodeEnvelope(const std::string &text);
    PARTOUT_RUNTIME_API static std::optional<Models::PartoutErrorPair> ParseCode(const std::string &text);
private:
    Models::PartoutErrorPair pair_;
    std::optional<Models::ParseErrorInfo> parse_info_;
};
}
