// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension LogOptions {
    public init(
        format: String = "%m",
        maxLevel: LogLevel = .debug,
        maxSize: UInt64 = 0,
        maxBufferedLines: UInt64 = 5000,
        maxAge: UInt64? = nil,
        maxHistoryBytes: UInt64 = 256 * 1024,
        maxPendingBytes: UInt64 = 256 * 1024
    ) {
        self.format = format
        self.maxLevel = maxLevel
        self.maxSize = maxSize
        self.maxBufferedLines = maxBufferedLines
        self.maxAge = maxAge
        self.maxHistoryBytes = maxHistoryBytes
        self.maxPendingBytes = maxPendingBytes
    }
}
