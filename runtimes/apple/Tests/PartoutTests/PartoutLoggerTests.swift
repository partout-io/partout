// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct PartoutLoggerTests {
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
        let lines = backend.currentLines(sinceLast: 60, maxLevel: .debug)
        #expect(lines.map(\.message) == ["[\(profileId.uuidString)] redacted"])
    }
}
