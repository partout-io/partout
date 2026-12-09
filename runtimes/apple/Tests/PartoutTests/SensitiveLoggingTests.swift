// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

// Shares serialization with the other tests that change global logging privacy.
extension PartoutErrorTests {
    struct SensitiveLoggingTests {
        @Test(arguments: [false, true])
        func addressDescriptionFollowsPrivacy(logsPrivateData: Bool) throws {
            let previous = PartoutLogger.default
            defer { PartoutLogger.register(previous) }
            PartoutLogger.register(PartoutLogger(logsPrivateData: logsPrivateData))
            let sut = try #require(Address(rawValue: "1.1.1.1"))
            #expect(sut.asSensitiveAddress(.global) == sut.debugDescription(withSensitiveData: logsPrivateData))
        }

        @Test
        func givenData_whenAsSensitive_thenOmitsSensitiveData() throws {
            let sut = Data(hex: "12345678abcdef")
            #expect(sut.debugDescription(withSensitiveData: true) == "[7 bytes, 12345678abcdef]")
            #expect(sut.debugDescription(withSensitiveData: false) == "[7 bytes]")
        }

        @Test
        func givenString_whenAsSensitive_thenOmitsSensitiveData() throws {
            let sut = "some string"
            #expect(sut.debugDescription(withSensitiveData: true) == sut)
            #expect(sut.debugDescription(withSensitiveData: false) == PartoutLogger.redactedValue)
        }
    }
}
