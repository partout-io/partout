// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include "Errors.h"
#include <winrt/base.h>
#include <system_error>

namespace Partout::WinRT {
PartoutError FromException(std::exception_ptr reason) {
    try {
        if (reason) std::rethrow_exception(reason);
    } catch (const PartoutError &error) {
        if (error.Code().value == Models::PartoutErrorCode::unhandled && error.reason)
            return FromException(error.reason);
        return error;
    } catch (const winrt::hresult_error &error) {
        using Code = Models::PartoutErrorCode;
        switch (error.code().value) {
            case E_ACCESSDENIED:
                // Keep a portable permission condition and the original HRESULT cause.
                try {
                    std::throw_with_nested(std::system_error(std::make_error_code(std::errc::permission_denied)));
                } catch (...) {
                    return PartoutError::FromCurrentException();
                }
            case E_ABORT:
            case HRESULT_FROM_WIN32(ERROR_CANCELLED):
                return PartoutError({Code::operationCancelled}, {}, reason);
            case HRESULT_FROM_WIN32(ERROR_TIMEOUT):
                return PartoutError({Code::timeout}, {}, reason);
            case E_INVALIDARG:
                return PartoutError({Code::invalidValue}, {}, reason);
            case E_OUTOFMEMORY:
                return PartoutError({Code::outOfMemory}, {}, reason);
            case E_NOTIMPL:
                return PartoutError({Code::requiredImplementation}, {}, reason);
            default:
                return PartoutError({Code::ioFailure}, {}, reason);
        }
    } catch (...) {}
    return PartoutError::FromException(reason);
}
}
