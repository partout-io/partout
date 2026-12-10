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
        let logger = PartoutLog.shared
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
                logger.append(.info, message: message())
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
        #expect(logger.live(60, .debug).last?.message == PartoutLog.redactedValue)
    }

    @Test(arguments: ["%t - %m", "%t - %c %m"])
    func configuredFormatMatchesPersistedAndLiveText(format: String) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        PartoutLoggingBackend.configure(url: directory.appendingPathComponent("log"), options: .withDefaults(format: format))
        let profileId = UUID(uuidString: "abcdef12-1111-1111-1111-111111111111")!
        PartoutLog.shared.append(.info, context: LogContext(profileId: profileId), message: "native")
        pp_log_id(profileId, .runtime, .info, "swift profile")
        pp_log_g(.runtime, .info, "swift")
        PartoutLog.shared.flush()
        let lines = PartoutLog.shared.live(60, .debug)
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
        PartoutLog.shared.append(.info, context: context, message: "message")
        let line = try #require(PartoutLog.shared.live(60, .debug).last)
        #expect(line.context == context)
        #expect(line.message == "[\(context.profileId!.uuidString.prefix(8))] message")
        PartoutLog.shared.append(.info, context: LogContext(category: "global"), message: "global")
        #expect(PartoutLog.shared.live(60, .debug).last?.context == LogContext(category: "global"))
        PartoutLog.shared.append(.info, message: "uncategorized")
        #expect(PartoutLog.shared.live(60, .debug).last?.context == nil)
    }

    @Test(arguments: [false, true])
    func startupPreservesExistingLogs(privateData: Bool) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("log")
        try "previous session\n".write(to: url, atomically: true, encoding: .utf8)
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(), privateData: privateData)
        PartoutLog.shared.append(.info, message: "current session")
        PartoutLog.shared.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.contains("previous session"))
        #expect(text.contains("current session"))
        PartoutLog.shared.update(nil, true)
        PartoutLog.shared.update(nil, false)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
    }

    @Test
    func initializationKeepsLiveLoggingAfterFlushFailures() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let options = LogOptions.withDefaults(maxLevel: .debug, maxSize: 1024, maxHistoryLines: 10)
        PartoutLoggingBackend.configure(url: directory, options: options)
        PartoutLog.shared.append(.info, message: "after failed flush")
        PartoutLog.shared.flush()
        #expect(PartoutLog.shared.live(60, .debug).last?.message == "after failed flush")
        let file = directory.appendingPathComponent("file")
        try "not a directory".write(to: file, atomically: true, encoding: .utf8)
        for privateData in [false, true] {
            PartoutLoggingBackend.configure(url: file.appendingPathComponent("log"), options: options, privateData: privateData)
            PartoutLog.shared.append(.info, message: "still logging")
            #expect(PartoutLog.shared.live(60, .debug).last?.message == "still logging")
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
        let messages = PartoutLog.shared.live(60, .debug).map(\.message)
        #expect(messages.filter { $0 == "swift message" }.count == 1)
        #expect(messages.filter { $0 == "native message" }.count == 1)
        PartoutLog.shared.update(.info, nil)
        #expect(PartoutLog.shared.maxLevel == .info)
        pp_log_g(.runtime, .debug, "filtered")
        partout_log_append(4, nil, "native filtered")
        PartoutLog.shared.update(.debug, nil)
        PartoutLog.shared.update(nil, nil)
        PartoutLog.shared.update(.debug, true)
        #expect(PartoutLog.shared.live(60, .debug).map(\.message) == messages)
        PartoutLog.shared.flush()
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
        PartoutLog.shared.append(.info, message: "persisted secret")
        PartoutLog.shared.flush()
        PartoutLog.shared.append(.info, message: "pending secret")
        PartoutLog.shared.update(nil, false)
        #expect(!PartoutLog.shared.logsPrivateData)
        #expect(PartoutLog.shared.live(60, .debug).isEmpty)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
        PartoutLog.shared.append(.info, message: "public")
        PartoutLog.shared.flush()
        let text = try String(contentsOf: url, encoding: .utf8)
        #expect(text.contains("public"))
        #expect(!text.contains("secret"))
        #expect("secret".asSensitive() == PartoutLog.redactedValue)
    }

    @Test
    func keepsLocalSettingsAfterPrivacyResetFailure() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(), privateData: true)
        #expect(PartoutLog.shared.maxLevel == .debug)
        #expect(PartoutLog.shared.logsPrivateData)
        try FileManager.default.removeItem(at: url)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: false)

        PartoutLog.shared.update(.info, false)

        #expect(PartoutLog.shared.maxLevel == .info)
        #expect(!PartoutLog.shared.logsPrivateData)
        pp_log_g(.runtime, .debug, "filtered")
        pp_log_g(.runtime, .info, "secret".asSensitive())
        #expect(PartoutLog.shared.live(60, .debug).map(\.message) == [PartoutLog.redactedValue])
    }

    @Test
    func quietLoggerStillResetsItsExistingFile() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let url = directory.appendingPathComponent("tunnel.log")
        try "previous secret".write(to: url, atomically: true, encoding: .utf8)
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .fault, maxSize: 1024, maxHistoryLines: 10), privateData: true)
        PartoutLog.shared.update(.fault, true)
        PartoutLog.shared.update(.fault, false)
        #expect(try String(contentsOf: url, encoding: .utf8).isEmpty)
    }

    @Test
    func pendingByteLimitFlushesBeforeTheLineThreshold() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tunnel.log")
        PartoutLoggingBackend.configure(url: url, options: .withDefaults(maxLevel: .debug, maxSize: 1_000_000, maxHistoryLines: 5000, maxPendingBytes: 2048))
        PartoutLog.shared.update(.debug, true)
        let message = String(repeating: "x", count: 1024)
        for index in 0..<400 {
            PartoutLog.shared.append(.info, message: "record-\(index): \(message)")
        }
        PartoutLog.shared.flush()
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
        PartoutLog.shared.update(.debug, true)
        PartoutLog.shared.append(.info, message: "first")
        PartoutLog.shared.append(.info, message: "second")
        PartoutLog.shared.flush()
        #expect(PartoutLog.shared.live(60, .debug).map(\.message) == ["second"])
        #expect(try String(contentsOf: url, encoding: .utf8).contains("second"))
        let files = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
        #expect(files.contains { $0.lastPathComponent.hasPrefix("tunnel.log.") })
    }
}
