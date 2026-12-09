// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct MessageHandlerTests {
    @Test
    func logMessagesUseGeneratedLevelsAndMillisecondTimestamps() throws {
        let encoder = JSONEncoder.shared()
        encoder.outputFormatting = .sortedKeys
        #expect(try encoder.encodeJSON(LogLevel.allCases) == "[0,1,2,3,4]")
        #expect(LogLevel.fault < .debug)
        let input = Message.Input.debugLog(sinceLast: 60, maxLevel: .debug)
        #expect(try encoder.encodeJSON(input) == #"{"debugLog":{"maxLevel":4,"sinceLast":60}}"#)
        let output = Message.Output.debugLog(log: [
            LogLine(level: .info, message: "hello", timestampMs: 1_700_000_000_123)
        ])
        let json = #"{"debugLog":{"log":[{"level":3,"message":"hello","timestampMs":1700000000123}]}}"#
        #expect(try encoder.encodeJSON(output) == json)
        #expect(try JSONDecoder.shared().decode(Message.Output.self, from: Data(json.utf8)) == output)
    }

    @Test
    func givenTunnel_whenSendMessage_thenTranslatesDataToInputOutput() async throws {
        let timestampMs: Int64 = 1_700_000_000_123
        let log: [LogLine] = [
            .init(level: .notice, message: "one", timestampMs: timestampMs),
            .init(level: .notice, message: "two", timestampMs: timestampMs),
            .init(level: .notice, message: "three", timestampMs: timestampMs)
        ]
        let output = Message.Output.debugLog(log: log)
        let strategy = FakeTunnelStrategy { _ in
            (try? JSONEncoder.shared().encode(output)) ?? Data()
        }
        let sut = PartoutTunnel(.global, strategy: strategy) { _ in
            SharedTunnelEnvironment(profileId: nil)
        }

        let inputMessage = Message.Input.debugLog(sinceLast: 60.0, maxLevel: .debug)
        let input = try JSONEncoder.shared().encode(inputMessage)
        let expOutputMessage = try #require(try await sut.sendMessage(
            input,
            to: UniqueID() // unused
        ))
        let expOutput = try JSONDecoder.shared().decode(Message.Output.self, from: expOutputMessage)
        #expect(expOutput == output)
    }
}
