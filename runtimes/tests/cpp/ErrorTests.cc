// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#include <partout/shared/PartoutError.h>
#include <cassert>
#include <exception>

int main() {
    std::exception_ptr captured;
    try {
        // The throw must originate in the runtime, not in this executable.
        Partout::PartoutError::DecodeEnvelope(
            R"({"code":"parsing","payload":{"recognizedType":"OpenVPN","subCode":"unsupportedCompression","arguments":[]}})"
        );
        return 1;
    } catch (const Partout::PartoutError &error) {
        assert(error.Code().value == Partout::Models::PartoutErrorCode::parsing);
        const auto code = error.OpenVPNCode();
        assert(code && code->value == Partout::Models::OpenVPNErrorCode::unsupportedCompression);
        captured = std::current_exception();
    } catch (...) {
        return 2;
    }
    // AppError retains and rethrows the cause before localizing it.
    try {
        std::rethrow_exception(captured);
    } catch (const Partout::PartoutError &error) {
        assert(error.ParseInfo());
        assert(!error.RequiresPassphrase());
        return 0;
    } catch (...) {
        return 3;
    }
}
