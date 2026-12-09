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

/// Swift formatting/redaction settings and access to the logging backend.
public struct PartoutLogger: Sendable {
    public typealias PrintFunction = @Sendable (PartoutLoggerContext, String) -> String

    public let backend: (any LoggingBackend)?
    public let willPrint: PrintFunction
    public private(set) var maxLevel: DebugLog.Level
    public private(set) var logsAddresses: Bool
    public private(set) var logsModules: Bool
    public private(set) var logsRawBytes: Bool

    public init(
        backend: (any LoggingBackend)? = nil,
        maxLevel: DebugLog.Level = .debug,
        logsAddresses: Bool = false,
        logsModules: Bool = false,
        logsRawBytes: Bool = false,
        willPrint: @escaping PrintFunction = { $1 }
    ) {
        self.backend = backend
        self.maxLevel = maxLevel
        self.logsAddresses = logsAddresses
        self.logsModules = logsModules
        self.logsRawBytes = logsRawBytes
        self.willPrint = willPrint
    }

    public func appendLog(_ level: DebugLog.Level, message: String) {
        guard level <= maxLevel else { return }
        backend?.append(level, message: message)
    }
}

extension PartoutLogger {
    private static let queue = DispatchQueue(label: "PartoutLogger")
    nonisolated(unsafe) private static var globalLogger = PartoutLogger()

    public static var `default`: PartoutLogger {
        queue.sync { globalLogger }
    }

    public static func register(_ logger: PartoutLogger) {
        queue.sync {
            globalLogger = logger
            globalLogger.configureBackend()
        }
    }

    /// Updates Swift redaction and native filtering without replacing the backend.
    public static func update(
        maxLevel: DebugLog.Level? = nil,
        logsAddresses: Bool? = nil,
        logsModules: Bool? = nil,
        logsRawBytes: Bool? = nil
    ) {
        queue.sync {
            let previous = globalLogger
            if let maxLevel { globalLogger.maxLevel = maxLevel }
            if let logsAddresses { globalLogger.logsAddresses = logsAddresses }
            if let logsModules { globalLogger.logsModules = logsModules }
            if let logsRawBytes { globalLogger.logsRawBytes = logsRawBytes }
            guard globalLogger.maxLevel != previous.maxLevel ||
                    globalLogger.logsAddresses != previous.logsAddresses ||
                    globalLogger.logsModules != previous.logsModules ||
                    globalLogger.logsRawBytes != previous.logsRawBytes else { return }
            globalLogger.configureBackend()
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
