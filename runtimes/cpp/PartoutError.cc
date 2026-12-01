// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/PartoutError.h>
#include <partout/models/OpenVPNErrorCode.h>
#include <system_error>
#include <new>

namespace Partout {
PartoutError::PartoutError(
    Models::PartoutErrorCode value, std::optional<Json> context, std::exception_ptr cause
) : std::runtime_error("Partout operation failed"), code(value), payload(std::move(context)), reason(cause) {}

PartoutError PartoutError::FromException(std::exception_ptr cause, Models::PartoutErrorCode fallback) {
    if (cause) {
        try {
            std::rethrow_exception(cause);
        } catch (const PartoutError &error) {
            return error;
        } catch (const std::bad_alloc &) {
            fallback.value = Models::PartoutErrorCode::outOfMemory;
        } catch (const std::system_error &error) {
            if (error.code() == std::errc::operation_canceled) fallback.value = Models::PartoutErrorCode::operationCancelled;
            else if (error.code() == std::errc::timed_out) fallback.value = Models::PartoutErrorCode::timeout;
            else fallback.value = Models::PartoutErrorCode::ioFailure;
        } catch (const std::invalid_argument &) {
            if (fallback.value == Models::PartoutErrorCode::unhandled)
                fallback.value = Models::PartoutErrorCode::invalidValue;
        } catch (...) {}
    }
    return PartoutError(fallback, {}, cause);
}

PartoutError PartoutError::FromPair(const Models::PartoutErrorPair &pair) {
    // The ABI payload contains only the subcode; the envelope owns the code.
    return PartoutError(pair.code, pair.subCode ? std::optional<Json>(Json{{"subCode", *pair.subCode}}) : std::nullopt);
}

std::optional<Models::ParseErrorInfo> PartoutError::ParseInfo() const {
    if (code.value != Models::PartoutErrorCode::parsing || !payload) return {};
    try {
        return Models::ParseErrorInfo::FromJson(*payload);
    } catch (...) {
        return {};
    }
}

Models::PartoutErrorPair PartoutError::ErrorPair() const {
    Models::PartoutErrorPair result;
    result.code = code;
    try {
        if (payload) {
            const auto subcode = payload->Find("subCode");
            if (subcode && subcode->IsString()) result.subCode = subcode->Get<std::string>();
        }
    } catch (...) {}
    return result;
}


std::optional<Models::OpenVPNErrorCode> PartoutError::OpenVPNCode() const {
    const auto info = ParseInfo();
    std::optional<std::string> token;
    if (info && info->recognizedType && info->recognizedType->value == Models::ModuleType::OpenVPN)
        token = info->subCode;
    else if (code.value == Models::PartoutErrorCode::openVPN)
        token = ErrorPair().subCode;
    if (!token) return {};
    try {
        return Models::OpenVPNErrorCode::FromJson(Json(*token));
    } catch (...) {
        return {};
    }
}


std::optional<Models::WireGuardErrorCode> PartoutError::WireGuardCode() const {
    const auto info = ParseInfo();
    std::optional<std::string> token;
    if (info && info->recognizedType && info->recognizedType->value == Models::ModuleType::WireGuard)
        token = info->subCode;
    else if (code.value == Models::PartoutErrorCode::wireGuard)
        token = ErrorPair().subCode;
    if (!token) return {};
    try {
        return Models::WireGuardErrorCode::FromJson(Json(*token));
    } catch (...) {
        return {};
    }
}

bool PartoutError::RequiresPassphrase() const {
    const auto info = ParseInfo();
    if (!info || !info->recognizedType || info->recognizedType->value != Models::ModuleType::OpenVPN) return false;
    const auto subcode = OpenVPNCode();
    return subcode && (subcode->value == Models::OpenVPNErrorCode::passphraseRequired ||
                       subcode->value == Models::OpenVPNErrorCode::unableToDecrypt);
}

Json PartoutError::DecodeEnvelope(const std::string &text) {
    try {
        const auto envelope = Models::ABIEnvelope::FromJson(Json::Parse(text));
        if (envelope.code) throw PartoutError(*envelope.code, envelope.payload);
        if (!envelope.payload || envelope.payload->IsNull()) throw PartoutError({Models::PartoutErrorCode::decoding});
        return *envelope.payload;
    } catch (const PartoutError &) {
        throw;
    } catch (...) {
        throw FromCurrentException({Models::PartoutErrorCode::decoding});
    }
}

std::optional<Models::PartoutErrorPair> PartoutError::ParseCode(const std::string &text) {
    const auto separator = text.find('.');
    try {
        Models::PartoutErrorPair result;
        result.code = Models::PartoutErrorCode::FromJson(Json(text.substr(0, separator)));
        if (separator != std::string::npos) {
            if (separator + 1 == text.size()) return {};
            result.subCode = text.substr(separator + 1);
        }
        return result;
    } catch (...) {
        return {};
    }
}
}
