// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public struct LoggingOptions: Codable, Sendable {
    public let maxLevel: LogLevel

    public let maxSize: UInt64

    /// Maximum retained live-history entries (at least one).
    public let maxBufferedLines: Int

    /// Maximum age of archived files and retained live-history entries.
    public let maxAge: TimeInterval?

    public init(
        maxLevel: LogLevel = .debug,
        maxSize: UInt64 = 0,
        maxBufferedLines: Int = 5000,
        maxAge: TimeInterval? = nil
    ) {
        self.maxLevel = maxLevel
        self.maxSize = maxSize
        self.maxBufferedLines = maxBufferedLines
        self.maxAge = maxAge
    }
}
