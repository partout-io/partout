// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public protocol LoggingBackend: Sendable {
    func append(_ level: LogLevel, context: LogContext?, message: String)
    func update(level: LogLevel, privateData: Bool) throws
    func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine]
    func flush()
}
