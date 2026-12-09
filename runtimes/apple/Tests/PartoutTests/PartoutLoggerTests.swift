// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct PartoutLoggerTests {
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
    func filtersBeforeEvaluatingAndPreservesFormatting() throws {
        let backend = MemoryLoggingBackend()
        let logger = PartoutLogger(backend: backend, maxLevel: .info, willPrint: {
            "[\($0.profileId?.uuidString ?? "GLOBAL")] \($1)"
        })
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
        #expect(lines.map(\.message) == ["[\(profileId.uuidString)] redacted"])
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
