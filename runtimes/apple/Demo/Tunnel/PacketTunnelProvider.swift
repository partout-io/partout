// SPDX-FileCopyrightText: 2025 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

@preconcurrency import NetworkExtension
import PartoutRuntime

extension NSObject: @retroactive @unchecked Sendable {}

final class PacketTunnelProvider: NEPacketTunnelProvider, @unchecked Sendable {
    private var ctx: PartoutLoggerContext?

    private var runtime: PartoutProviderRuntime?

    override func startTunnel(options: [String: NSObject]? = nil) async throws {
        do {
            let profile = try Profile(withNEProvider: self, decoder: .shared)
            runtime = try PartoutProviderRuntime(
                provider: self,
                profile: profile,
                options: .init(
                    dnsFallbackServers: [],
                    logsSnapshots: false
                ),
                defaults: Demo.tunnelDefaults,
                logsPrivateData: false,
                cacheDir: FileManager.default.temporaryDirectory.path(),
                minDataCountDelta: 0
            )

            let backend = try NativeLoggingBackend(
                url: Demo.Log.tunnelURL,
                options: .init(
                    format: "%t - %c %m",
                    maxLevel: Demo.Log.maxLevel,
                    maxSize: Demo.Log.maxSize,
                    maxBufferedLines: Demo.Log.maxBufferedLines
                ),
                privateData: true
            )
            PartoutLogger.register(PartoutLogger(backend: backend, maxLevel: Demo.Log.maxLevel, logsPrivateData: true))

            let ctx = PartoutLoggerContext(profile.id)
            self.ctx = ctx

            try await runtime?.startTunnel()
        } catch {
            flushLog()
            throw error
        }
    }

    override func stopTunnel(with reason: NEProviderStopReason) async {
        await runtime?.stopTunnel()
        runtime = nil
        flushLog()
    }

    override func cancelTunnelWithError(_ error: Error?) {
        flushLog()
        super.cancelTunnelWithError(error)
    }

    override func handleAppMessage(_ messageData: Data) async -> Data? {
        await runtime?.handleAppMessage(messageData)
    }

    override func wake() {
        runtime?.wake()
    }

    override func sleep() async {
        await runtime?.sleep()
    }
}

private extension PacketTunnelProvider {
    func flushLog() {
        PartoutLogger.default.backend?.flush()
        Task {
            try? await Task.sleep(milliseconds: Demo.Log.saveInterval)
            flushLog()
        }
    }
}
