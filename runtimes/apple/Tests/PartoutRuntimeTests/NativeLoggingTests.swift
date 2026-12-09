// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import Testing

@Suite(.serialized)
struct NativeLoggingTests {
    @Test(arguments: ["%t - %m", "%t - %c %m"])
    func configuredFormatMatchesPersistedAndLiveText(format: String) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let backend = NativeLoggingBackend(url: directory.appendingPathComponent("log"), options: .withDefaults(format: format))
        let profileId = UUID(uuidString: "abcdef12-1111-1111-1111-111111111111")!
        backend.append(.info, context: LogContext(profileId: profileId), message: "native")
        PartoutLogger.register(PartoutLogger(backend: backend))
        pp_log_id(profileId, .runtime, .info, "swift profile")
        pp_log_g(.runtime, .info, "swift")
        backend.flush()
        let lines = backend.live(sinceLast: 60, maxLevel: .debug)
        let text = try String(contentsOf: backend.url, encoding: .utf8)
        #expect(text == lines.map(\.message).joined(separator: "\n") + "\n")
        let formatter = DateFormatter()
        formatter.dateFormat = "HH:mm:ss"
        for line in lines {
            #expect(line.message.hasPrefix(formatter.string(from: line.timestamp) + " - "))
        }
        #expect(lines.contains { $0.message.hasSuffix(format.contains("%c") ? " - [ABCDEF12] native" : " - native") })
        #expect(lines.dropLast().last?.message.hasSuffix(format.contains("%c") ? " - [ABCDEF12] swift profile" : " - swift profile") == true)
        #expect(lines.last?.message.hasSuffix(format.contains("%c") ? " - [GLOBAL] swift" : " - swift") == true)
    }

    @Test
    func retainsCategoryAndProfileContext() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let backend = NativeLoggingBackend(url: directory.appendingPathComponent("log"), options: .withDefaults(format: "%c %m"))
        let context = LogContext(category: "custom", profileId: UUID())
        backend.append(.info, context: context, message: "message")
        let line = try #require(backend.live(sinceLast: 60, maxLevel: .debug).last)
        #expect(line.context == context)
        #expect(line.message == "[\(context.profileId!.uuidString.prefix(8))] message")
        backend.append(.info, context: LogContext(category: "global"), message: "global")
        #expect(backend.live(sinceLast: 60, maxLevel: .debug).last?.context == LogContext(category: "global"))
        backend.append(.info, message: "uncategorized")
        #expect(backend.live(sinceLast: 60, maxLevel: .debug).last?.context == nil)
    }

    @Test
    func initializationKeepsLiveLoggingAfterResetAndFlushFailures() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let options = LogOptions.withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10)
        let backend = NativeLoggingBackend(url: directory, options: options)
        backend.append(.info, message: "after failed reset")
        backend.flush()
        #expect(backend.live(sinceLast: 60, maxLevel: .debug).last?.message == "after failed reset")
        // Even if the path becomes writable, persistence stays disabled for this session.
        try FileManager.default.removeItem(at: directory)
        backend.flush()
        #expect(!FileManager.default.fileExists(atPath: directory.path))
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let file = directory.appendingPathComponent("file")
        try "not a directory".write(to: file, atomically: true, encoding: .utf8)
        for privateData in [false, true] {
            let backend = NativeLoggingBackend(url: file.appendingPathComponent("log"), options: options, privateData: privateData)
            backend.append(.info, message: "still logging")
            #expect(backend.live(sinceLast: 60, maxLevel: .debug).last?.message == "still logging")
        }
    }

    @Test
    func writesOnceAndPreservesHistoryAcrossLevelChanges() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let backend = NativeLoggingBackend(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10), privateData: true)
        PartoutLogger.register(PartoutLogger(backend: backend, logsPrivateData: true))
        pp_log_g(.runtime, .info, "swift message")
        partout_log_append(3, nil, "native message")
        let messages = backend.live(sinceLast: 60, maxLevel: .debug).map(\.message)
        #expect(messages.filter { $0 == "swift message" }.count == 1)
        #expect(messages.filter { $0 == "native message" }.count == 1)
        let snapshot = PartoutLogger.default
        PartoutLogger.update(maxLevel: .info)
        #expect(snapshot.maxLevel == .debug)
        #expect(PartoutLogger.default.maxLevel == .info)
        pp_log_g(.runtime, .debug, "filtered")
        partout_log_append(4, nil, "native filtered")
        PartoutLogger.update(maxLevel: .debug)
        PartoutLogger.update()
        PartoutLogger.update(maxLevel: .debug, logsPrivateData: true)
        #expect(backend.live(sinceLast: 60, maxLevel: .debug).map(\.message) == messages)
        #expect(PartoutLogger.default.backend === backend)
        backend.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.components(separatedBy: "swift message").count == 2)
        #expect(text.components(separatedBy: "native message").count == 2)
    }

    @Test
    func privacyResetClearsNativeFilesAndHistory() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let options = LogOptions.withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10)
        let previous = NativeLoggingBackend(url: url, options: options, privateData: true)
        PartoutLogger.register(PartoutLogger(backend: previous, logsPrivateData: true))
        previous.append(.info, message: "persisted secret")
        previous.flush()
        previous.append(.info, message: "pending secret")
        PartoutLogger.update(logsPrivateData: false)
        #expect(!PartoutLogger.default.logsPrivateData)
        #expect("secret".asSensitive(.global) == PartoutLogger.redactedValue)
        #expect(PartoutLogger.default.backend === previous)
        #expect(previous.live(sinceLast: 60, maxLevel: .debug).isEmpty)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        PartoutLogger.default.appendLog(.info, message: "public")
        previous.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.contains("public"))
        #expect(!text.contains("secret"))
    }

    @Test
    func quietLoggerStillResetsItsExistingFile() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let url = directory.appendingPathComponent("tunnel.log")
        try "previous secret".write(to: url, atomically: true, encoding: .utf8)
        let backend = NativeLoggingBackend(url: url, options: .withDefaults(maxLevel: .fault, maxSize: 1024, maxHistoryLines: 10), privateData: true)
        try backend.update(level: .fault, privateData: true)
        try backend.update(level: .fault, privateData: false)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
    }

    @Test
    func pendingByteLimitFlushesBeforeTheLineThreshold() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let backend = NativeLoggingBackend(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 1_000_000, maxHistoryLines: 5000, maxPendingBytes: 2048))
        try backend.update(level: .debug, privateData: true)
        let message = String(repeating: "x", count: 1024)
        for index in 0..<400 {
            backend.append(.info, message: "record-\(index): \(message)")
        }
        backend.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.components(separatedBy: "record-").count == 401)
        #expect(text.contains("record-399:"))
    }

    @Test
    func flushKeepsHistoryAndRotatesUsingNativeNames() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let backend = NativeLoggingBackend(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 6, maxHistoryLines: 1))
        try backend.update(level: .debug, privateData: true)
        backend.append(.info, message: "first")
        backend.append(.info, message: "second")
        backend.flush()
        #expect(backend.live(sinceLast: 60, maxLevel: .debug).map(\.message) == ["second"])
        #expect(try String(contentsOf: url, encoding: .utf8).contains("second"))
        let files = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
        #expect(files.contains { $0.lastPathComponent.hasPrefix("tunnel.log.") })
    }
}
