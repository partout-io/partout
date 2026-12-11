// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package io.partout

import io.partout.models.LogLevel
import io.partout.models.LogLine
import kotlinx.serialization.json.Json

object LoggingTest {
    @JvmStatic
    fun main(args: Array<String>) {
        check(!PartoutLog.logsPrivateData)
        check("private-address".asSensitive() == REDACTED_VALUE)
        check(null.asSensitive() == REDACTED_VALUE)
        val unprintable = object {
            override fun toString(): String = error("Redacted values must not be evaluated")
        }
        check(unprintable.asSensitive() == REDACTED_VALUE)
        PartoutLog.update(privateData = true)
        check("private-address".asSensitive() == "private-address")
        check(null.asSensitive() == "null")
        PartoutLog.update(privateData = false)
        check("private-address".asSensitive() == REDACTED_VALUE)

        val first = LogLine(LogLevel.info, "first", 1)
        val second = LogLine(LogLevel.info, "second", 2)
        // JSON escaping makes this record exceed the reply limit while fitting native history.
        val oversized = LogLine(LogLevel.info, "\"".repeat(70 * 1024), 3)
        val reply = Json.encodeLogReply(listOf(first, second, oversized))
        check(Json.decodeFromString<List<LogLine>>(reply) == listOf(first, second))
        check(reply.length <= 128 * 1024)
        check(Json.encodeLogReply(listOf(oversized)) == "[]")

        val large = first.copy(message = "x".repeat(70 * 1024))
        val newest = large.copy(timestampMs = 4)
        val bounded = Json.encodeLogReply(listOf(large, oversized, newest))
        check(Json.decodeFromString<List<LogLine>>(bounded) == listOf(newest))
        check(bounded.length <= 128 * 1024)
        println("Live log reply skips oversized records and preserves order and size limits")
    }
}
