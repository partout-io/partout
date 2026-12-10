// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

/// Serializes Swift formatting, submission, and runtime configuration updates.
public final class PartoutLogger: @unchecked Sendable {
    public static let shared = PartoutLogger()

    private let lock = NSRecursiveLock()
    private var destination: (any LoggingBackend)?
    private var configuration: (level: LogLevel, privateData: Bool)

    public init(
        backend: (any LoggingBackend)? = nil,
        maxLevel: LogLevel = .debug,
        logsPrivateData: Bool = false
    ) {
        destination = backend
        configuration = (maxLevel, logsPrivateData)
    }

    public var backend: (any LoggingBackend)? {
        lock.withLock { destination }
    }

    public var settings: (level: LogLevel, privateData: Bool) {
        get { lock.withLock { configuration } }
        set { update(newValue.level, newValue.privateData) }
    }

    public var maxLevel: LogLevel { settings.level }
    public var logsPrivateData: Bool { settings.privateData }

    /// Installs an already-configured backend at startup.
    public func configure(backend: (any LoggingBackend)?, maxLevel: LogLevel, logsPrivateData: Bool) {
        lock.withLock {
            destination = backend
            configuration = (maxLevel, logsPrivateData)
        }
    }

    public func appendLog(_ level: LogLevel, context: LogContext? = nil, message: @autoclosure () -> String) {
        lock.withLock {
            guard let destination, level <= configuration.level else { return }
            let privateData = configuration.privateData
            let text = message()
            // A formatter may change privacy recursively on this same thread.
            guard privateData == configuration.privateData else { return }
            destination.append(level, context: context, message: text)
        }
    }

    public func update(_ level: LogLevel?, _ privateData: Bool?) {
        lock.withLock {
            let next = (level ?? configuration.level, privateData ?? configuration.privateData)
            guard next != configuration else { return }
            // Zig applies these settings even if truncating the old log fails.
            configuration = next
            do {
                try destination?.update(level: next.0, privateData: next.1)
            } catch {
                NSLog("Partout: Unable to update logging: \(error)")
            }
        }
    }

    public func live(_ sinceLast: TimeInterval, _ maxLevel: LogLevel) -> [LogLine] {
        lock.withLock { destination?.live(sinceLast: sinceLast, maxLevel: maxLevel) ?? [] }
    }

    public func flush() {
        lock.withLock { destination?.flush() }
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
