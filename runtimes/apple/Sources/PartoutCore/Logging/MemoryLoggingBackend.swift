// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

public final class MemoryLoggingBackend: LoggingBackend, @unchecked Sendable {
    public let url: URL
    private let options: LogOptions
    private let lock = SemaphoreMutex()
    private var lines: [LogLine] = []
    private var level: LogLevel
    private var privateData = false

    public init(
        url: URL = URL(fileURLWithPath: "unused"),
        options: LogOptions = .withDefaults(),
        privateData: Bool = false
    ) {
        self.url = url
        self.options = options
        self.privateData = privateData
        level = options.maxLevel
    }

    public func update(level: LogLevel, privateData: Bool) throws {
        lock.lock()
        defer { lock.unlock() }
        if self.privateData && !privateData { lines.removeAll() }
        self.level = level
        self.privateData = privateData
    }

    public func append(_ level: LogLevel, context: LogContext? = nil, message: String) {
        lock.lock()
        defer { lock.unlock() }
        guard level <= self.level else { return }
        lines.append(.init(context: context, level: level, message: message, timestampMs: Int64(Date().timeIntervalSince1970 * 1000)))
        let excess = lines.count - max(1, Int(clamping: options.maxHistoryLines))
        if excess > 0 { lines.removeFirst(excess) }
    }

    public func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine] {
        lock.lock()
        defer { lock.unlock() }
        let since = Date(timeIntervalSinceNow: -sinceLast)
        return lines.filter { $0.timestamp >= since && $0.level <= maxLevel }
    }

    public func flush() {}
}
