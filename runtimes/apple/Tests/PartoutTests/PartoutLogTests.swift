// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct PartoutLogTests {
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
        let logger = PartoutLog()
        let context = LogContext(swiftCategory: .runtime)
        var evaluated = false
        func message() -> String { evaluated = true; return "unused" }
        logger.append(.info, context: context, message: message())
        logger.append(.info, message: message())
        #expect(!evaluated)
    }

    @Test
    func supportsRecursiveLoggingAndRedaction() {
        let capture = LogCapture()
        let logger = PartoutLog(backend: capture, logsPrivateData: true)
        let context = LogContext(swiftCategory: .runtime)
        func message() -> String {
            logger.append(.debug, context: context, message: "nested".debugDescription(withSensitiveData: logger.logsPrivateData))
            return "outer".debugDescription(withSensitiveData: logger.logsPrivateData)
        }
        logger.append(.info, context: context, message: message())
        #expect(capture.message == "outer")
    }

    @Test
    func discardsTextWhenFormatterDisablesPrivacy() {
        let capture = LogCapture()
        let logger = PartoutLog(backend: capture, logsPrivateData: true)
        let context = LogContext(swiftCategory: .runtime)
        func message() -> String {
            let text = "secret".debugDescription(withSensitiveData: logger.logsPrivateData)
            logger.update(nil, false)
            return text
        }
        logger.append(.info, context: context, message: message())
        #expect(capture.message == nil)
        logger.append(.info, context: context, message: "secret".debugDescription(withSensitiveData: logger.logsPrivateData))
        #expect(capture.message == PartoutLog.redactedValue)
    }

    @Test
    func filtersBeforeFormattingAndForwardsContext() {
        let capture = LogCapture()
        let logger = PartoutLog(backend: capture, maxLevel: .info)
        var evaluated = false
        func message() -> String { evaluated = true; return "message" }
        logger.append(.debug, context: .global, message: message())
        #expect(!evaluated)
        let id = UUID()
        logger.append(.info, context: LogContext(swiftCategory: .runtime, profileId: id), message: message())
        #expect(evaluated)
        #expect(capture.context?.profileId == id)
        #expect(capture.context?.category == LoggerCategory.runtime.rawValue)
        #expect(capture.message == "message")
        logger.append(.info, message: "uncategorized")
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
