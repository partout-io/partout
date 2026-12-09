// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension LogOptions {
    public static func withDefaults(
        format: String = "%m",
        maxLevel: LogLevel = .debug,
        maxSize: UInt64 = 0,
        maxAge: UInt64 = 0,
        maxHistoryLines: UInt64 = 5000,
        maxHistoryBytes: UInt64 = 256 * 1024,
        maxPendingBytes: UInt64 = 256 * 1024
    ) -> LogOptions {
        LogOptions(
            format: format,
            maxLevel: maxLevel,
            maxSize: maxSize,
            maxAge: maxAge,
            maxHistoryLines: maxHistoryLines,
            maxHistoryBytes: maxHistoryBytes,
            maxPendingBytes: maxPendingBytes
        )
    }
}
