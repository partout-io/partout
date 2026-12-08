// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public final class MemoryLoggingBackend: LoggingBackend, @unchecked Sendable {
    public let url: URL
    private let options: LoggingOptions
    private let lock = NSLock()
    private var lines: [DebugLog.Line] = []
    private var level: DebugLog.Level
    private var privateData = false

    public init(url: URL = URL(fileURLWithPath: "unused"), options: LoggingOptions = .init(maxLevel: .debug, maxSize: 0, maxBufferedLines: 5000)) {
        self.url = url
        self.options = options
        level = options.maxLevel
    }

    public func configure(level: DebugLog.Level, privateData: Bool) throws {
        lock.lock()
        defer { lock.unlock() }
        if self.privateData && !privateData { lines.removeAll() }
        self.level = level
        self.privateData = privateData
    }

    public func append(_ level: DebugLog.Level, message: String) {
        lock.lock()
        defer { lock.unlock() }
        guard level <= self.level else { return }
        lines.append(.init(timestamp: Date(), level: level, message: message))
        let excess = lines.count - max(1, options.maxBufferedLines)
        if excess > 0 { lines.removeFirst(excess) }
    }

    public func currentLines(sinceLast: TimeInterval, maxLevel: DebugLog.Level) -> [DebugLog.Line] {
        lock.lock()
        defer { lock.unlock() }
        let since = Date(timeIntervalSinceNow: -sinceLast)
        return lines.filter { $0.timestamp >= since && $0.level <= maxLevel }
    }

    public func save() {}
}
