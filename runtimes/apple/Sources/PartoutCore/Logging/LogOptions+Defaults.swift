// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension LogOptions {
    public init(
        format: String = "%m",
        maxLevel: LogLevel = .debug,
        maxSize: UInt64 = 0,
        maxBufferedLines: Int = 5000,
        maxAge: TimeInterval? = nil
    ) {
        self.format = format
        self.maxLevel = maxLevel
        self.maxSize = maxSize
        self.maxBufferedLines = maxBufferedLines
        self.maxAge = maxAge
    }
}
