// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout

import io.partout.models.LogLine
import kotlinx.serialization.json.Json

internal const val REDACTED_VALUE = "<redacted>"

internal fun Any?.sensitiveDescription(logsPrivateData: Boolean): String =
    if (logsPrivateData) toString() else REDACTED_VALUE

internal fun logSensitiveError(
    logTag: String,
    message: String,
    error: Throwable,
    logsPrivateData: Boolean
) {
    if (logsPrivateData) {
        PartoutLog.e(logTag, message, error)
    } else {
        PartoutLog.e(logTag, "$message (${error.javaClass.name})")
    }
}

/** Bounds the UTF-16 reply below Binder's transaction limit. */
internal fun Json.encodeLogReply(lines: List<LogLine>): String {
    val limit = 128 * 1024
    var remaining = limit
    return lines.asReversed().map { encodeToString(it) }
        .filter { it.length + 1 <= limit }
        .takeWhile { remaining -= it.length + 1; remaining >= 0 }
        .asReversed().joinToString(",", "[", "]")
}
