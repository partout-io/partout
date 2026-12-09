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
    func forwardsCategory() {
        let backend = CategoryBackend()
        let logger = PartoutLogger(backend: backend)
        logger.log(.global, .runtime, .info, "message")
        #expect(backend.category == .runtime)
        logger.appendLog(.info, message: "uncategorized")
        #expect(backend.category == nil)
    }

    @Test
    func filtersBeforeEvaluatingAndPreservesContext() throws {
        let backend = MemoryLoggingBackend()
        let logger = PartoutLogger(backend: backend, maxLevel: .info)
        var evaluated = false
        func message() -> String {
            evaluated = true
            return "redacted"
        }
        logger.log(.global, .runtime, .debug, message())
        #expect(!evaluated)
        let profileId = UUID()
        logger.log(PartoutLoggerContext(profileId), .runtime, .info, message())
        #expect(evaluated)
        let lines = backend.live(sinceLast: 60, maxLevel: .debug)
        #expect(lines.map(\.message) == ["redacted"])
        #expect(lines.first?.context?.profileId == profileId)
    }
}

private final class CategoryBackend: LoggingBackend, @unchecked Sendable {
    let url = URL(fileURLWithPath: "unused")
    var category: LoggerCategory?

    func update(level: LogLevel, privateData: Bool) throws {}
    func append(_ level: LogLevel, context: LogContext?, message: String) {
        self.category = context?.category.map { LoggerCategory(rawValue: $0) }
    }
    func live(sinceLast: TimeInterval, maxLevel: LogLevel) -> [LogLine] { [] }
    func flush() {}
}
