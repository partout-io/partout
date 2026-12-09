// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public protocol LoggingBackend: AnyObject, Sendable {
    var url: URL { get }
    func update(level: LogLevel, privateData: Bool) throws
    func append(_ level: LogLevel, category: LoggerCategory?, message: String)
    func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine]
    func flush()
}

public enum LoggingFiles {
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
