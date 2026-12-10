// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import OSLog

/// A logging category, expressed as a unique raw string.
public struct LoggerCategory: RawRepresentable, Hashable, Sendable {
    private static let lock = SemaphoreMutex()
    private nonisolated(unsafe) static var loggers: [String: Logger] = [:]

    public let rawValue: String
    public var logger: Logger {
        Self.lock.with {
            Self.loggers[rawValue]!
        }
    }

    public init(rawValue: String) {
        self.rawValue = rawValue
        Self.lock.with {
            guard Self.loggers[rawValue] == nil else { return }
            Self.loggers[rawValue] = Logger(
                subsystem: PartoutCore.identifier,
                category: rawValue
            )
        }
    }
}

extension LogContext {
    public init(swiftCategory: LoggerCategory, profileId: Profile.ID? = nil) {
        self.init(category: swiftCategory.rawValue, profileId: profileId)
    }
}
