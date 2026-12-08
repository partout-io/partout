// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

/// The context of a log message.
public struct PartoutLoggerContext: Sendable {
    public static let global = PartoutLoggerContext()

    public var logger: PartoutLogger {
        .default
    }

    public let profileId: Profile.ID?

    private init() {
        profileId = nil
    }

    public init(_ profileId: Profile.ID) {
        self.profileId = profileId
    }
}

/// The common interface of a logger.
public protocol PartoutLoggerProtocol {
    var logsAddresses: Bool { get }

    var logsModules: Bool { get }

    var logsRawBytes: Bool { get }

    var assertsMissingLoggingCategory: Bool { get }
}

/// The global entity in charge of all the logging. Use a ``Builder`` to create one.
public final class PartoutLogger: PartoutLoggerProtocol, Sendable {
    public typealias PrintFunction = @Sendable (PartoutLoggerContext, String) -> String

    private let destinations: [LoggerCategory: LoggerDestination]

    private let backend: (any LoggingBackend)?

    private let localMapper: @Sendable (DebugLog.Line) -> String

    public let maxLevel: DebugLog.Level

    /// Enables logging of public network addresses (defaults to false).
    public let logsAddresses: Bool

    /// Enables logging of modules (defaults to false).
    public let logsModules: Bool

    /// Enables logging of raw bytes (default to false).
    public let logsRawBytes: Bool

    /// Throws an assertion if logging to an unregistered category.
    public let assertsMissingLoggingCategory: Bool

    /// The print function.
    public let willPrint: PrintFunction

    fileprivate init(
        destinations: [LoggerCategory: LoggerDestination],
        backend: (any LoggingBackend)?,
        localMapper: @escaping @Sendable (DebugLog.Line) -> String,
        maxLevel: DebugLog.Level,
        logsAddresses: Bool,
        logsModules: Bool,
        logsRawBytes: Bool,
        assertsMissingLoggingCategory: Bool,
        willPrint: @escaping PrintFunction
    ) {
        self.destinations = destinations
        self.backend = backend
        self.localMapper = localMapper
        self.maxLevel = maxLevel
        self.logsAddresses = logsAddresses
        self.logsModules = logsModules
        self.logsRawBytes = logsRawBytes
        self.assertsMissingLoggingCategory = assertsMissingLoggingCategory
        self.willPrint = willPrint
    }

    deinit {
        // Do NOT use pp_log here, it might be self!
        NSLog("Partout: Deinit PartoutLogger")
    }

    public func destination(for category: LoggerCategory) -> LoggerDestination? {
        destinations[category]
    }
}

// MARK: Global

extension PartoutLogger {
    private static let queue = DispatchQueue(label: "PartoutLogger")

    nonisolated(unsafe)
    private static var globalLogger = PartoutLogger.Builder().build()

    public static var `default`: PartoutLogger {
        queue.sync {
            globalLogger
        }
    }
}

extension PartoutLogger {
    /// Changes filtering without replacing native history or pending writes.
    public static func setMaxLevel(_ level: DebugLog.Level) {
        queue.sync {
            guard globalLogger.maxLevel != level else { return }
            globalLogger = globalLogger.withMaxLevel(level)
            globalLogger.configureBackend()
        }
    }

    func withMaxLevel(_ level: DebugLog.Level) -> PartoutLogger {
        PartoutLogger(
            destinations: destinations,
            backend: backend,
            localMapper: localMapper,
            maxLevel: level,
            logsAddresses: logsAddresses,
            logsModules: logsModules,
            logsRawBytes: logsRawBytes,
            assertsMissingLoggingCategory: assertsMissingLoggingCategory,
            willPrint: willPrint
        )
    }

    public static func register(_ logger: PartoutLogger) {
        queue.sync {
            globalLogger = logger
            logger.configureBackend()
        }
    }

    private func configureBackend() {
        do {
            try backend?.configure(level: maxLevel, privateData: logsAddresses || logsModules || logsRawBytes)
        } catch {
            NSLog("Partout: Unable to configure logging: \(error)")
        }
    }
}

// MARK: - Persistence

extension PartoutLogger {
    public var hasLocalLogger: Bool {
        backend != nil
    }

    public var localLoggerURL: URL? {
        backend?.url
    }

    public func appendLog(_ level: DebugLog.Level, message: String) {
        guard level <= maxLevel else { return }
        backend?.append(level, message: message)
    }

    public func currentLogLines(sinceLast: TimeInterval, maxLevel: DebugLog.Level) -> [DebugLog.Line] {
        backend?.currentLines(sinceLast: sinceLast, maxLevel: maxLevel) ?? []
    }

    public func currentLog(sinceLast: TimeInterval, maxLevel: DebugLog.Level) -> [String] {
        currentLogLines(sinceLast: sinceLast, maxLevel: maxLevel).map(localMapper)
    }

    public func flushLog() {
        backend?.save()
    }
}

// MARK: - Builder

extension PartoutLogger {

    /// The way to create a ``PartoutLogger``.
    public struct Builder: PartoutLoggerProtocol, Sendable {
        private var destinations: [LoggerCategory: LoggerDestination] = [:]

        public var backend: (any LoggingBackend)?

        public var localMapper: @Sendable (DebugLog.Line) -> String = { $0.message }

        public var maxLevel: DebugLog.Level = .debug

        public var logsAddresses = false

        public var logsModules = false

        public var logsRawBytes = false

        public var assertsMissingLoggingCategory = false

        public var willPrint: PrintFunction = { $1 }

        public init() {
        }

        public mutating func setDestination(_ destination: LoggerDestination, for categories: [LoggerCategory]) {
            categories.forEach {
                destinations[$0] = destination
            }
        }

        public func build() -> PartoutLogger {
            PartoutLogger(
                destinations: destinations,
                backend: backend,
                localMapper: localMapper,
                maxLevel: maxLevel,
                logsAddresses: logsAddresses,
                logsModules: logsModules,
                logsRawBytes: logsRawBytes,
                assertsMissingLoggingCategory: assertsMissingLoggingCategory,
                willPrint: willPrint
            )
        }
    }
}
