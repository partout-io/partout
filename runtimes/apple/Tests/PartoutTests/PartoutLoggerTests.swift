// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct PartoutLoggerTests {
    @Test
    func preservesOptionsDefaultsAndWireFormat() throws {
        let defaults = LogOptions.withDefaults()
        #expect(defaults.format == "%m")
        #expect(defaults.maxLevel == .debug)
        #expect(defaults.maxSize == 0)
        #expect(defaults.maxHistoryLines == 5000)
        #expect(defaults.maxAge == 0)
        #expect(defaults.maxHistoryBytes == 256 * 1024)
        #expect(defaults.maxPendingBytes == 256 * 1024)

        let json = Data(#"{"format":"%m","maxLevel":3,"maxSize":1024,"maxHistoryLines":10,"maxAge":60,"maxHistoryBytes":262144,"maxPendingBytes":262144}"#.utf8)
        let options = try JSONDecoder().decode(LogOptions.self, from: json)
        #expect(options == LogOptions.withDefaults(
            maxLevel: .info, maxSize: 1024, maxAge: 60, maxHistoryLines: 10
        ))
        let encoded = try JSONSerialization.jsonObject(with: JSONEncoder().encode(options)) as? NSDictionary
        #expect(encoded == (try JSONSerialization.jsonObject(with: json) as? NSDictionary))
    }

    @Test
    func doesNotFormatWithoutDestination() {
        let logger = PartoutLogger()
        let context = LogContext(category: LoggerCategory.runtime.rawValue)
        var evaluated = false
        func message() -> String { evaluated = true; return "unused" }
        logger.appendLog(.info, context: context, message: message())
        logger.appendLog(.info, message: message())
        #expect(!evaluated)
    }

    @Test
    func supportsRecursiveLoggingAndRedaction() {
        let capture = LogCapture()
        let logger = PartoutLogger(backend: capture, logsPrivateData: true)
        let context = LogContext(category: LoggerCategory.runtime.rawValue)
        func message() -> String {
            logger.appendLog(.debug, context: context, message: "nested".debugDescription(withSensitiveData: logger.logsPrivateData))
            return "outer".debugDescription(withSensitiveData: logger.logsPrivateData)
        }
        logger.appendLog(.info, context: context, message: message())
        #expect(capture.message == "outer")
    }

    @Test
    func discardsTextWhenFormatterDisablesPrivacy() {
        let capture = LogCapture()
        let logger = PartoutLogger(backend: capture, logsPrivateData: true)
        let context = LogContext(category: LoggerCategory.runtime.rawValue)
        func message() -> String {
            let text = "secret".debugDescription(withSensitiveData: logger.logsPrivateData)
            logger.update(nil, false)
            return text
        }
        logger.appendLog(.info, context: context, message: message())
        #expect(capture.message == nil)
        logger.appendLog(.info, context: context, message: "secret".debugDescription(withSensitiveData: logger.logsPrivateData))
        #expect(capture.message == PartoutLogger.redactedValue)
    }

    @Test
    func filtersBeforeFormattingAndForwardsContext() {
        let capture = LogCapture()
        let logger = PartoutLogger(backend: capture, maxLevel: .info)
        var evaluated = false
        func message() -> String { evaluated = true; return "message" }
        logger.appendLog(.debug, context: .global, message: message())
        #expect(!evaluated)
        let id = UUID()
        logger.appendLog(.info, context: LogContext(category: LoggerCategory.runtime.rawValue, profileId: id), message: message())
        #expect(evaluated)
        #expect(capture.context?.profileId == id)
        #expect(capture.context?.category == LoggerCategory.runtime.rawValue)
        #expect(capture.message == "message")
        logger.appendLog(.info, message: "uncategorized")
        #expect(capture.context == nil)
        #expect(capture.message == "uncategorized")
    }
}

private final class LogCapture: LoggingBackend, @unchecked Sendable {
    var context: LogContext?
    var message: String?

    func append(_ level: LogLevel, context: LogContext?, message: String) {
        self.context = context
        self.message = message
    }
    func update(level: LogLevel, privateData: Bool) { message = nil }
    func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine] { [] }
    func flush() {}
}
