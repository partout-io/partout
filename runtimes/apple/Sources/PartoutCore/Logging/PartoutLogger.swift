// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

/// Serializes Swift formatting, submission, and runtime configuration updates.
public final class PartoutLogger: @unchecked Sendable {
    public static let shared = PartoutLogger()

    private let lock = NSRecursiveLock()
    private var _backend: (any LoggingBackend)?
    private var _settings: (level: LogLevel, privateData: Bool)

    public init(
        backend: (any LoggingBackend)? = nil,
        maxLevel: LogLevel = .debug,
        logsPrivateData: Bool = false
    ) {
        _backend = backend
        _settings = (maxLevel, logsPrivateData)
    }

    public var backend: (any LoggingBackend)? {
        lock.withLock { _backend }
    }

    public var settings: (level: LogLevel, privateData: Bool) {
        get { lock.withLock { _settings } }
        set { update(newValue.level, newValue.privateData) }
    }

    public var maxLevel: LogLevel { settings.level }
    public var logsPrivateData: Bool { settings.privateData }

    /// Installs an already-configured backend at startup.
    public func configure(backend: (any LoggingBackend)?, maxLevel: LogLevel, logsPrivateData: Bool) {
        lock.withLock {
            _backend = backend
            _settings = (maxLevel, logsPrivateData)
        }
    }

    public func appendLog(_ level: LogLevel, context: LogContext? = nil, message: @autoclosure () -> String) {
        lock.withLock {
            guard let _backend, level <= _settings.level else { return }
            let privateData = _settings.privateData
            let text = message()
            // A formatter may change privacy recursively on this same thread.
            guard privateData == _settings.privateData else { return }
            _backend.append(level, context: context, message: text)
        }
    }

    public func update(_ level: LogLevel?, _ privateData: Bool?) {
        lock.withLock {
            let nextSettings = (level ?? _settings.level, privateData ?? _settings.privateData)
            guard nextSettings != _settings else { return }
            // Zig applies these settings even if truncating the old log fails.
            _settings = nextSettings
            do {
                try _backend?.update(level: nextSettings.0, privateData: nextSettings.1)
            } catch {
                NSLog("Partout: Unable to update logging: \(error)")
            }
        }
    }

    public func live(_ sinceLast: TimeInterval, _ maxLevel: LogLevel) -> [LogLine] {
        lock.withLock { _backend?.live(sinceLast: sinceLast, maxLevel: maxLevel) ?? [] }
    }

    public func flush() {
        lock.withLock { _backend?.flush() }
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
