// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@preconcurrency import OSLog

/// One process-wide native logger, initialized at application or tunnel startup.
public final class NativeLoggingBackend: LoggingBackend, Sendable {
    public let url: URL

    private static let loggerLock = SemaphoreMutex()
    nonisolated(unsafe) private static var loggers: [LoggerCategory: Logger] = [:]

    public init(url: URL, options: LoggingOptions, privateData: Bool = false) throws {
        self.url = url
        if !privateData { try PartoutLogger.reset(at: url) }
        var age = UInt64(max(0, options.maxAge ?? 0))
        withUnsafePointer(to: &age) { agePointer in
            var args = partout_log_options(
                level: Int32(options.maxLevel.rawValue),
                private_data: privateData,
                max_file_bytes: options.maxSize,
                max_history_lines: max(1, options.maxBufferedLines),
                max_history_bytes: 0,
                max_age_seconds: options.maxAge == nil ? nil : agePointer,
                callback: { _, rawLevel, context, message in
                    guard let level = LogLevel(rawValue: Int(rawLevel)),
                          let message else { return }
                    let id = context?.pointee.profile_id.flatMap {
                        UUID(uuidString: String(cString: $0))
                    }
                    let category = context?.pointee.category.map {
                        LoggerCategory(rawValue: String(cString: $0))
                    } ?? .core
                    let text = NativeLoggingBackend.formatted(String(cString: message), profileId: id)
                    NativeLoggingBackend.osLogger(for: category)
                        .log(level: level.osLogType, "\(text, privacy: .public)")
                },
                ctx: nil
            )
            partout_log_init(&args)
        }
        guard url.filePath().withCString({ partout_log_flush($0) }) else {
            throw PartoutError(.ioFailure)
        }
    }

    public func update(level: LogLevel, privateData: Bool) throws {
        guard partout_log_update(Int32(level.rawValue), privateData) else {
            throw PartoutError(.ioFailure)
        }
    }

    public func append(_ level: LogLevel, context: LogContext? = nil, message: String) {
        guard let context else {
            partout_log_append(Int32(level.rawValue), nil, message)
            return
        }
        context.category.withCString { category in
            (context.profileId?.uuidString).withCString { profileId in
                var context = partout_log_context(profile_id: profileId, category: category)
                partout_log_append(Int32(level.rawValue), &context, message)
            }
        }
    }

    public func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine] {
        do {
            let milliseconds = Date(timeIntervalSinceNow: -sinceLast).timeIntervalSince1970 * 1000
            guard milliseconds.isFinite,
                  milliseconds >= Double(Int64.min),
                  milliseconds < Double(Int64.max) else {
                throw PartoutError(.invalidValue)
            }
            guard let pointer = partout_log_live(
                Int64(milliseconds), Int32(maxLevel.rawValue)
            ) else {
                throw PartoutError(.decoding)
            }
            defer { free(pointer) }
            let json = Data(String(cString: pointer).utf8)
            let data = try JSONDecoder().decode([LogLine].self, from: json)
            return data.map { line in
                var line = line
                line.message = Self.formatted(line.message, profileId: line.context?.profileId)
                return line
            }
        } catch {
            NSLog("Partout: Unable to fetch live log: \(error)")
            return []
        }
    }

    public func flush() {
        guard url.filePath().withCString({ partout_log_flush($0) }) else {
            NSLog("Partout: Unable to flush log")
            return
        }
    }

    private static func osLogger(for category: LoggerCategory) -> Logger {
        loggerLock.lock()
        defer { loggerLock.unlock() }
        if let logger = loggers[category] { return logger }
        let logger = Logger(subsystem: PartoutCore.identifier, category: category.rawValue)
        loggers[category] = logger
        return logger
    }

    private static func formatted(_ message: String, profileId: UUID?) -> String {
        guard let profileId else { return message }
        return "[\(profileId.uuidString.prefix(8))] \(message)"
    }
}

private extension LogLevel {
    var osLogType: OSLogType {
        switch self {
        case .fault:
            return .fault
        case .error:
            return .error
        case .notice:
            return .default
        case .info:
            return .info
        case .debug:
            return .debug
        }
    }
}

private extension Optional where Wrapped == String {
    func withCString<Result>(_ body: (UnsafePointer<CChar>?) -> Result) -> Result {
        guard let value = self else { return body(nil) }
        return value.withCString(body)
    }
}
