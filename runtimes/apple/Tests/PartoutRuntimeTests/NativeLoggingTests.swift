// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import Testing

@Suite(.serialized)
struct NativeLoggingTests {
    @Test
    func initializationReportsResetAndFlushFailures() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let options = LoggingOptions(maxLevel: .debug, maxSize: 1024, maxBufferedLines: 10)
        #expect(throws: (any Error).self) {
            try NativeLoggingBackend(url: directory, options: options)
        }
        let file = directory.appendingPathComponent("file")
        try "not a directory".write(to: file, atomically: true, encoding: .utf8)
        #expect(throws: (any Error).self) {
            try NativeLoggingBackend(url: file.appendingPathComponent("log"), options: options, privateData: true)
        }
    }

    @Test
    func writesOnceAndPreservesHistoryAcrossLevelChanges() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let destination = Capture()
        let backend = try NativeLoggingBackend(url: url, options: .init(maxLevel: .debug, maxSize: 1024, maxBufferedLines: 10))
        var builder = PartoutLogger.Builder()
        builder.backend = backend
        builder.localMapper = { "mapped: \($0.message)" }
        builder.setDestination(destination, for: [.runtime, .core])
        builder.logsModules = true
        PartoutLogger.register(builder.build())
        pp_log_g(.runtime, .info, "swift message")
        partout_log(3, "native message")
        let logger = PartoutLogger.default
        let messages = logger.currentLogLines(sinceLast: 60, maxLevel: .debug).map(\.message)
        #expect(messages.filter { $0 == "swift message" }.count == 1)
        #expect(messages.filter { $0 == "native message" }.count == 1)
        #expect(destination.messages.isEmpty) // OS output goes through the native callback only.
        #expect(logger.currentLog(sinceLast: 60, maxLevel: .debug).contains("mapped: swift message"))
        PartoutLogger.setMaxLevel(.info)
        pp_log_g(.runtime, .debug, "filtered")
        PartoutLogger.setMaxLevel(.debug)
        #expect(PartoutLogger.default.currentLogLines(sinceLast: 60, maxLevel: .debug).map(\.message) == messages)
        logger.flushLog()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.components(separatedBy: "swift message").count == 2)
        #expect(text.components(separatedBy: "native message").count == 2)
    }

    @Test
    func privacyResetClearsNativeFilesAndHistory() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let options = LoggingOptions(maxLevel: .debug, maxSize: 1024, maxBufferedLines: 10)
        var builder = PartoutLogger.Builder()
        let previous = try NativeLoggingBackend(url: url, options: options)
        builder.backend = previous
        builder.logsModules = true
        PartoutLogger.register(builder.build())
        previous.append(.info, message: "persisted secret")
        previous.save()
        previous.append(.info, message: "pending secret")
        builder.logsModules = false
        PartoutLogger.register(builder.build())
        #expect(PartoutLogger.default.currentLogLines(sinceLast: 60, maxLevel: .debug).isEmpty)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        PartoutLogger.default.appendLog(.info, message: "public")
        PartoutLogger.default.flushLog()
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
        let backend = try NativeLoggingBackend(url: url, options: .init(maxLevel: .fault, maxSize: 1024, maxBufferedLines: 10), privateData: true)
        try backend.configure(level: .fault, privateData: true)
        try backend.configure(level: .fault, privateData: false)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
    }

    @Test
    func pendingByteLimitFlushesBeforeTheLineThreshold() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let backend = try NativeLoggingBackend(url: url, options: .init(maxLevel: .debug, maxSize: 1_000_000, maxBufferedLines: 5000))
        try backend.configure(level: .debug, privateData: true)
        let message = String(repeating: "x", count: 1024)
        for index in 0..<400 {
            backend.append(.info, message: "record-\(index): \(message)")
        }
        backend.save()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.components(separatedBy: "record-").count == 401)
        #expect(text.contains("record-399:"))
    }

    @Test
    func flushKeepsHistoryAndRotatesUsingNativeNames() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        let backend = try NativeLoggingBackend(url: url, options: .init(maxLevel: .debug, maxSize: 40, maxBufferedLines: 1))
        try backend.configure(level: .debug, privateData: true)
        backend.append(.info, message: "first")
        backend.append(.info, message: "second")
        backend.save()
        #expect(backend.currentLines(sinceLast: 60, maxLevel: .debug).map(\.message) == ["second"])
        #expect(try String(contentsOf: url, encoding: .utf8).contains("second"))
        let files = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
        #expect(files.contains { $0.lastPathComponent.hasPrefix("tunnel.log.") })
    }
}

private final class Capture: LoggerDestination, @unchecked Sendable {
    private let lock = NSLock()
    private var values: [String] = []
    var messages: [String] {
        lock.lock()
        defer { lock.unlock() }
        return values
    }
    func append(_ level: DebugLog.Level, _ msg: String) {
        lock.lock()
        defer { lock.unlock() }
        values.append(msg)
    }
}
