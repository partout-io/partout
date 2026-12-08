// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

/// One process-wide native logger, initialized at application or tunnel startup.
public final class NativeLoggingBackend: LoggingBackend, Sendable {
    public let url: URL
    private static let destination = OSLogDestination(.core)

    public init(url: URL, options: LoggingOptions, privateData: Bool = false) throws {
        self.url = url
        if !privateData { try LoggingFiles.reset(at: url) }
        var age = UInt64(max(0, options.maxAge ?? 0))
        withUnsafePointer(to: &age) { agePointer in
            var args = partout_init_args(logging: partout_logging_options(
                level: Int32(options.maxLevel.rawValue),
                private_data: privateData,
                max_file_bytes: options.maxSize,
                max_history_lines: max(1, options.maxBufferedLines),
                max_history_bytes: 0,
                max_age_seconds: options.maxAge == nil ? nil : agePointer,
                callback: { _, profileId, rawLevel, message in
                    guard let level = DebugLog.Level(rawValue: Int(rawLevel)), let message else { return }
                    let id = profileId.flatMap { UUID(uuidString: String(cString: $0)) }
                    NativeLoggingBackend.destination.append(level, NativeLoggingBackend.formatted(String(cString: message), profileId: id))
                },
                ctx: nil
            ))
            partout_init(&args)
        }
        guard url.filePath().withCString({ partout_log_flush($0) }) else {
            throw PartoutError(.ioFailure)
        }
    }

    public func configure(level: DebugLog.Level, privateData: Bool) throws {
        guard partout_log_update(Int32(level.rawValue), privateData) else {
            throw PartoutError(.ioFailure)
        }
    }

    public func append(_ level: DebugLog.Level, message: String) {
        message.withCString { partout_log(Int32(level.rawValue), $0) }
    }

    public func currentLines(sinceLast: TimeInterval, maxLevel: DebugLog.Level) -> [DebugLog.Line] {
        do {
            return try PartoutRuntime().liveLog(since: Date(timeIntervalSinceNow: -sinceLast), maxLevel: maxLevel).compactMap { line in
                guard let level = DebugLog.Level(rawValue: line.level) else { return nil }
                return DebugLog.Line(timestamp: line.timestamp, level: level,
                                     message: Self.formatted(line.message, profileId: line.context?.profileId))
            }
        } catch {
            NSLog("Partout: Unable to fetch live log: \(error)")
            return []
        }
    }

    public func save() {
        if !url.filePath().withCString({ partout_log_flush($0) }) {
            NSLog("Partout: Unable to flush log")
        }
    }

    private static func formatted(_ message: String, profileId: UUID?) -> String {
        guard let profileId else { return message }
        return "[\(profileId.uuidString.prefix(8))] \(message)"
    }
}
