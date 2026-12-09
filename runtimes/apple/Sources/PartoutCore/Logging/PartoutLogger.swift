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
    public private(set) var maxLevel: LogLevel
    public private(set) var logsPrivateData: Bool

    public init(
        backend: (any LoggingBackend)? = nil,
        maxLevel: LogLevel = .debug,
        logsPrivateData: Bool = false,
        willPrint: @escaping PrintFunction = { $1 }
    ) {
        self.backend = backend
        self.maxLevel = maxLevel
        self.logsPrivateData = logsPrivateData
        self.willPrint = willPrint
    }

    public func appendLog(_ level: LogLevel, message: String) {
        guard level <= maxLevel else { return }
        backend?.append(level, context: nil, message: message)
    }
}

extension PartoutLogger {
    private static let queue = DispatchQueue(label: "PartoutLogger")
    nonisolated(unsafe) private static var globalLogger = PartoutLogger()

    public static var `default`: PartoutLogger {
        queue.sync { globalLogger }
    }

    /// Installs the façade; configure its backend before registration.
    public static func register(_ logger: PartoutLogger) {
        queue.sync {
            globalLogger = logger
        }
    }

    /// Updates Swift redaction and native filtering without replacing the backend.
    public static func update(
        maxLevel: LogLevel? = nil,
        logsPrivateData: Bool? = nil
    ) {
        queue.sync {
            let previous = globalLogger
            if let maxLevel { globalLogger.maxLevel = maxLevel }
            if let logsPrivateData { globalLogger.logsPrivateData = logsPrivateData }
            guard globalLogger.maxLevel != previous.maxLevel ||
                    globalLogger.logsPrivateData != previous.logsPrivateData else { return }
            globalLogger.updateBackend()
        }
    }

    private func updateBackend() {
        do {
            try backend?.update(level: maxLevel, privateData: logsPrivateData)
        } catch {
            NSLog("Partout: Unable to configure logging: \(error)")
        }
    }
}

extension PartoutLogger {
    public static func reset(at url: URL) throws {
        guard FileManager.default.fileExists(atPath: url.filePath()) else { return }
        try "".write(to: url, atomically: true, encoding: .utf8)
    }

    public static func availableLogs(at url: URL) -> [Date: URL] {
        let parent = url.deletingLastPathComponent()
        let prefix = url.lastPathComponent
        do {
            let fm = FileManager.default
            let contents = try fm.contentsOfDirectory(at: parent)
            return try contents.reduce(into: [:]) { found, item in
                let filename = item.lastPathComponent
                guard filename.hasPrefix(prefix) else {
                    return
                }
                let attrs = try fm.attributesOfItem(atPath: item.filePath())
                guard let mdate = attrs[.modificationDate] as? Date else {
                    return
                }
                found[mdate] = item
            }
        } catch {
            return [:]
        }
    }

    public static func purgeLogs(at url: URL, beyond maxAge: TimeInterval? = nil, includingCurrent: Bool = true) {
        let logs = availableLogs(at: url)
        // Filter max age if provided, else purge everything.
        let minDate = maxAge.map {
            Date(timeIntervalSinceNow: -$0)
        }
        logs.forEach { date, logURL in
            guard includingCurrent || logURL.standardizedFileURL != url.standardizedFileURL else { // Skip current log
                return
            }
            if let minDate, date >= minDate { return }
            try? FileManager.default.removeItem(at: logURL)
        }
    }
}
