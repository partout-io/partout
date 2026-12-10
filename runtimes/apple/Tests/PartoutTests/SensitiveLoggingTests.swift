// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@testable import PartoutCore
import Testing

struct SensitiveLoggingTests {
    @Test(arguments: [false, true])
    func addressDescriptionFollowsPrivacy(logsPrivateData: Bool) throws {
        let sut = try #require(Address(rawValue: "1.1.1.1"))
        #expect(sut.debugDescription(withSensitiveData: logsPrivateData) == (logsPrivateData ? "1.1.1.1" : PartoutLogger.redactedValue))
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
