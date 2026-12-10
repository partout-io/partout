// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "Log.h"
#include <cstdarg>
#include <cstdio>
#include <vector>

namespace {

void WriteMessage(partout_log_level level, const char *format, va_list args) noexcept {
    if (!format) return;
    va_list copy;
    va_copy(copy, args);
    const int size = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    if (size < 0) return;

    try {
        std::vector<char> message(static_cast<size_t>(size) + 1);
        if (std::vsnprintf(message.data(), message.size(), format, args) != size) return;
        partout_log_append(level, nullptr, message.data());
    } catch (...) {
        // Diagnostics must not propagate exceptions to the caller.
    }
}

} // namespace

namespace Partout::Log {

void Append(partout_log_level level, const char *format, ...) {
    va_list args;
    va_start(args, format);
    WriteMessage(level, format, args);
    va_end(args);
}
} // namespace Partout::Log
