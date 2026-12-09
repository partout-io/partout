// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public protocol LoggingBackend: AnyObject, Sendable {
    var url: URL { get }
    func update(level: LogLevel, privateData: Bool) throws
    func append(_ level: LogLevel, context: LogContext?, message: String)
    func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine]
    func flush()
}
