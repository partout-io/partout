// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutCore
import Testing

struct MemoryLoggingBackendTests {
    @Test
    func keepsLogsInMemoryAndResetsPrivacy() throws {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        let backend = MemoryLoggingBackend(url: url, options: .init(maxLevel: .debug, maxSize: 1024, maxBufferedLines: 10))
        try backend.configure(level: .info, privateData: true)
        backend.append(.debug, message: "filtered")
        backend.append(.info, message: "private")
        backend.save()
        #expect(backend.currentLines(sinceLast: 60, maxLevel: .debug).map(\.message) == ["private"])
        #expect(!FileManager.default.fileExists(atPath: url.path))
        try backend.configure(level: .info, privateData: false)
        #expect(backend.currentLines(sinceLast: 60, maxLevel: .debug).isEmpty)
    }
}
