// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import Testing

@Suite(.serialized)
struct PartoutLoggingBackendTests {
    @Test(arguments: [false, true])
    func privacyResetWaitsForFormattingAndSubmission(usesContext: Bool) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(), privateData: true)
        let logger = PartoutLogger.shared
        let context = LogContext(swiftCategory: .runtime)
        let formatted = DispatchSemaphore(value: 0)
        let resumeFormatting = DispatchSemaphore(value: 0)
        let updateStarted = DispatchSemaphore(value: 0)
        let updateFinished = DispatchSemaphore(value: 0)
        let work = DispatchGroup()
        defer { resumeFormatting.signal() }

        DispatchQueue.global().async(group: work) {
            func message() -> String {
                let text = "private-before-toggle".asSensitive()
                formatted.signal()
                #expect(resumeFormatting.wait(timeout: .now() + 2) == .success)
                return text
            }
            if usesContext {
                pp_log(context, .info, message())
            } else {
                logger.appendLog(.info, message: message())
            }
        }
        guard formatted.wait(timeout: .now() + 2) == .success else {
            Issue.record("Formatting did not start")
            return
        }
        DispatchQueue.global().async(group: work) {
            updateStarted.signal()
            logger.update(nil, false)
            updateFinished.signal()
        }
        #expect(updateStarted.wait(timeout: .now() + 2) == .success)
        #expect(updateFinished.wait(timeout: .now() + 0.05) == .timedOut)
        resumeFormatting.signal()
        guard work.wait(timeout: .now() + 2) == .success else {
            Issue.record("Logging and privacy update did not finish")
            return
        }
        logger.flush()
        #expect(logger.live(60, .debug).isEmpty)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        pp_log(context, .info, "secret".asSensitive())
        #expect(logger.live(60, .debug).last?.message == PartoutLogger.redactedValue)
    }

    @Test(arguments: ["%t - %m", "%t - %c %m"])
    func configuredFormatMatchesPersistedAndLiveText(format: String) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        PartoutLoggingBackend.configure(url: directory.appendingPathComponent("log"), options: .withDefaults(format: format))
        let profileId = UUID(uuidString: "abcdef12-1111-1111-1111-111111111111")!
        PartoutLogger.shared.appendLog(.info, context: LogContext(profileId: profileId), message: "native")
        pp_log_id(profileId, .runtime, .info, "swift profile")
        pp_log_g(.runtime, .info, "swift")
        PartoutLogger.shared.flush()
        let lines = PartoutLogger.shared.live(60, .debug)
        let text = try String(contentsOf: directory.appendingPathComponent("log"), encoding: .utf8)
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
        PartoutLoggingBackend.configure(url: directory.appendingPathComponent("log"), options: .withDefaults(format: "%c %m"))
        let context = LogContext(category: "custom", profileId: UUID())
        PartoutLogger.shared.appendLog(.info, context: context, message: "message")
        let line = try #require(PartoutLogger.shared.live(60, .debug).last)
        #expect(line.context == context)
        #expect(line.message == "[\(context.profileId!.uuidString.prefix(8))] message")
        PartoutLogger.shared.appendLog(.info, context: LogContext(category: "global"), message: "global")
        #expect(PartoutLogger.shared.live(60, .debug).last?.context == LogContext(category: "global"))
        PartoutLogger.shared.appendLog(.info, message: "uncategorized")
        #expect(PartoutLogger.shared.live(60, .debug).last?.context == nil)
    }

    @Test(arguments: [false, true], [false, true])
    func startupResetRespectsPolicyAndPrivacy(resetOnStart: Bool, privateData: Bool) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("log")
        try "previous session\n".write(to: url, atomically: true, encoding: .utf8)
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(), privateData: privateData, resetOnStart: resetOnStart)
        PartoutLogger.shared.appendLog(.info, message: "current session")
        PartoutLogger.shared.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.contains("previous session") == (!resetOnStart || privateData))
        #expect(text.contains("current session"))
        if !resetOnStart {
            PartoutLogger.shared.update(nil, true)
            PartoutLogger.shared.update(nil, false)
            #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        }
    }

    @Test
    func initializationKeepsLiveLoggingAfterResetAndFlushFailures() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let options = LogOptions.withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10)
        PartoutLoggingBackend.configure(url: directory, options: options)
        PartoutLogger.shared.appendLog(.info, message: "after failed reset")
        PartoutLogger.shared.flush()
        #expect(PartoutLogger.shared.live(60, .debug).last?.message == "after failed reset")
        // Even if the path becomes writable, persistence stays disabled for this session.
        try FileManager.default.removeItem(at: directory)
        PartoutLogger.shared.flush()
        #expect(!FileManager.default.fileExists(atPath: directory.path))
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let file = directory.appendingPathComponent("file")
        try "not a directory".write(to: file, atomically: true, encoding: .utf8)
        for privateData in [false, true] {
            PartoutLoggingBackend.configure(url: file.appendingPathComponent("log"), options: options, privateData: privateData)
            PartoutLogger.shared.appendLog(.info, message: "still logging")
            #expect(PartoutLogger.shared.live(60, .debug).last?.message == "still logging")
        }
    }

    @Test
    func writesOnceAndPreservesHistoryAcrossLevelChanges() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10), privateData: true)
        pp_log_g(.runtime, .info, "swift message")
        partout_log_append(3, nil, "native message")
        let messages = PartoutLogger.shared.live(60, .debug).map(\.message)
        #expect(messages.filter { $0 == "swift message" }.count == 1)
        #expect(messages.filter { $0 == "native message" }.count == 1)
        PartoutLogger.shared.update(.info, nil)
        #expect(PartoutLogger.shared.maxLevel == .info)
        pp_log_g(.runtime, .debug, "filtered")
        partout_log_append(4, nil, "native filtered")
        PartoutLogger.shared.update(.debug, nil)
        PartoutLogger.shared.update(nil, nil)
        PartoutLogger.shared.update(.debug, true)
        #expect(PartoutLogger.shared.live(60, .debug).map(\.message) == messages)
        PartoutLogger.shared.flush()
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
        PartoutLoggingBackend.configure(url: url, options: options, privateData: true)
        PartoutLogger.shared.appendLog(.info, message: "persisted secret")
        PartoutLogger.shared.flush()
        PartoutLogger.shared.appendLog(.info, message: "pending secret")
        PartoutLogger.shared.update(nil, false)
        #expect(!PartoutLogger.shared.logsPrivateData)
        #expect(PartoutLogger.shared.live(60, .debug).isEmpty)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        PartoutLogger.shared.appendLog(.info, message: "public")
        PartoutLogger.shared.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.contains("public"))
        #expect(!text.contains("secret"))
        #expect("secret".asSensitive() == PartoutLogger.redactedValue)
    }

    @Test
    func keepsLocalSettingsAfterPrivacyResetFailure() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(), privateData: true)
        #expect(PartoutLogger.shared.maxLevel == .debug)
        #expect(PartoutLogger.shared.logsPrivateData)
        try FileManager.default.removeItem(at: url)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: false)

        PartoutLogger.shared.update(.info, false)

        #expect(PartoutLogger.shared.maxLevel == .info)
        #expect(!PartoutLogger.shared.logsPrivateData)
        pp_log_g(.runtime, .debug, "filtered")
        pp_log_g(.runtime, .info, "secret".asSensitive())
        #expect(PartoutLogger.shared.live(60, .debug).map(\.message) == [PartoutLogger.redactedValue])
    }

    @Test
    func quietLoggerStillResetsItsExistingFile() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let url = directory.appendingPathComponent("tunnel.log")
        try "previous secret".write(to: url, atomically: true, encoding: .utf8)
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .fault, maxSize: 1024, maxHistoryLines: 10), privateData: true)
        PartoutLogger.shared.update(.fault, true)
        PartoutLogger.shared.update(.fault, false)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
    }

    @Test
    func pendingByteLimitFlushesBeforeTheLineThreshold() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 1_000_000, maxHistoryLines: 5000, maxPendingBytes: 2048))
        PartoutLogger.shared.update(.debug, true)
        let message = String(repeating: "x", count: 1024)
        for index in 0..<400 {
            PartoutLogger.shared.appendLog(.info, message: "record-\(index): \(message)")
        }
        PartoutLogger.shared.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.components(separatedBy: "record-").count == 401)
        #expect(text.contains("record-399:"))
    }

    @Test
    func flushKeepsHistoryAndRotatesUsingNativeNames() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 6, maxHistoryLines: 1))
        PartoutLogger.shared.update(.debug, true)
        PartoutLogger.shared.appendLog(.info, message: "first")
        PartoutLogger.shared.appendLog(.info, message: "second")
        PartoutLogger.shared.flush()
        #expect(PartoutLogger.shared.live(60, .debug).map(\.message) == ["second"])
        #expect(try String(contentsOf: url, encoding: .utf8).contains("second"))
        let files = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
        #expect(files.contains { $0.lastPathComponent.hasPrefix("tunnel.log.") })
    }
}
