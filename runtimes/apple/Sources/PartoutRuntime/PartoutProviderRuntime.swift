// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import NetworkExtension

public final class PartoutProviderRuntime: Sendable {
    private let daemon = Daemon()
    private let ctx: LogContext
    public let profile: Profile
    public let environment: UserDefaultsEnvironment
    private let controller: PartoutTunnelController
    private let messageHandler: DefaultMessageHandler
    private let options: TunnelControllerOptions
    private let cacheDir: String?
    private let minDataCountDelta: Int64?
    private let cryptoBackend: CryptoBackend?
    private let featureFlags: Set<DaemonFeatureFlag>

    public init(
        provider: NEPacketTunnelProvider,
        profile: Profile,
        options: TunnelControllerOptions,
        defaults: UserDefaults,
        cacheDir: String? = nil,
        minDataCountDelta: Int64? = nil,
        cryptoBackend: CryptoBackend? = nil,
        featureFlags: Set<DaemonFeatureFlag> = []
    ) throws {
        ctx = LogContext(swiftCategory: .runtime, profileId: profile.id)
        self.profile = profile
        let environment = UserDefaultsEnvironment(profileId: profile.id, defaults: defaults)
        self.environment = environment
        controller = PartoutTunnelController(
            ctx,
            provider: provider,
            options: options,
            environment: environment
        )
        messageHandler = DefaultMessageHandler(ctx, environment: environment)
        self.options = options
        self.cacheDir = cacheDir
        self.minDataCountDelta = minDataCountDelta
        self.cryptoBackend = cryptoBackend
        self.featureFlags = featureFlags
    }

    deinit {
        pp_log(ctx, .debug, "Deinit runtime")
    }

    public func startTunnel() async throws {
        pp_log(ctx, .notice, "Start runtime")

        let profileJSON = try JSONEncoder.shared().encodeJSON(profile.asTaggedProfile)
        let loggedProfileJSON = profileJSON.asSensitive()
        pp_log(ctx, .debug, "Profile JSON: \(loggedProfileJSON)")

        let retainedController = Unmanaged.passRetained(controller)
        let retainedEnvironment = Unmanaged.passRetained(environment)
        var bindings = partout_daemon_bindings(
            controller: retainedController.toOpaque(),
            controller_functions: PartoutTunnelController.functions,
            events: .asDaemonEvents(retainedEnvironment.toOpaque()),
            release: { bindings in
                if let rawController = bindings?.pointee.controller {
                    Unmanaged<PartoutTunnelController>.fromOpaque(rawController).release()
                }
                if let rawEnvironment = bindings?.pointee.events.ctx {
                    Unmanaged<UserDefaultsEnvironment>.fromOpaque(rawEnvironment).release()
                }
            }
        )
        controller.setNetworkLoggingEnabled(true)
        let result = profileJSON.withCString { profile in
            let cCacheDir = cacheDir?.withCString {
                strdup($0)
            }
            defer {
                free(cCacheDir)
            }
            let daemonOptions = partout_daemon_options(
                starts_immediately: false,
                cancels_unrecoverable: false,
                cache_dir: cCacheDir,
                min_data_count_delta: UInt64(minDataCountDelta ?? .zero),
                crypto: cryptoBackend.map {
                    partout_crypto(UInt32($0.rawValue))
                } ?? PartoutCryptoDefault,
                feature_flags: featureFlags.toBitmask
            )
            return withUnsafePointer(to: &bindings) { bindingsPtr in
                var start_args = partout_daemon_start_args(
                    profile: profile,
                    options: daemonOptions,
                    bindings: bindingsPtr
                )
                return daemon.start(&start_args)
            }
        }
        let cResult = partout_completion_code(result)
        switch cResult {
        case PartoutCompletionCodeOK:
            break
        default:
            controller.setNetworkLoggingEnabled(false)
            pp_log(ctx, .fault, "Unable to start runtime: result=\(cResult)")
            throw PartoutError(.invalidValue)
        }
        pp_log(ctx, .notice, "Runtime started")
    }

    public func holdTunnel() async {
        pp_log(ctx, .notice, "Hold runtime")
        daemon.hold()
    }

    public func stopTunnel() async {
        pp_log(ctx, .notice, "Stop runtime")
        controller.setNetworkLoggingEnabled(false)
        daemon.stop()
    }

    public func cancelTunnelWithError(_: Error?) {}

    public func handleAppMessage(_ messageData: Data) async -> Data? {
        do {
            let input = try JSONDecoder.shared().decode(Message.Input.self, from: messageData)
            guard let output = try await messageHandler.handleMessage(input) else {
                return nil
            }
            let encodedOutput = try JSONEncoder.shared().encode(output)
            switch input {
            case .environment:
                break
            default:
                pp_log(ctx, .debug, "Message handled and response encoded (\(encodedOutput.count) bytes)")
            }
            return encodedOutput
        } catch {
            pp_log(ctx, .error, "Unable to handle runtime message: \(error)")
            return nil
        }
    }

    public func sleep() async {
        pp_log(ctx, .debug, "Runtime is about to sleep")
    }

    public nonisolated func wake() {
        pp_log(ctx, .debug, "Runtime is about to wake up")
    }
}

private final class Daemon: @unchecked Sendable {
    private let lock = SemaphoreMutex()
    private var handle: OpaquePointer?

    deinit {
        partout_daemon_stop(&handle)
    }

    func start(_ args: inout partout_daemon_start_args) -> Int32 {
        lock.with { partout_daemon_start(&handle, &args) }
    }

    func hold() {
        lock.with { partout_daemon_hold(&handle) }
    }

    func stop() {
        lock.with { partout_daemon_stop(&handle) }
    }
}

private extension partout_daemon_events {
    static func asDaemonEvents(_ thiz: UnsafeMutableRawPointer) -> partout_daemon_events {
        partout_daemon_events(
            ctx: thiz,
            set_connection_status: setConnectionStatus,
            set_data_count: setDataCount,
            set_last_error_code: setLastErrorCode,
            remove: remove
        )
    }

    static let setConnectionStatus: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?) -> Void = { ctx, status in
        guard let environment = environment(from: ctx), let status else {
            return
        }
        guard let value = ConnectionStatus(rawValue: String(cString: status)) else {
            return
        }
        environment.setEnvironmentValue(value, forKey: TunnelEnvironmentKeys.connectionStatus)
    }

    static let setDataCount: @convention(c) (UnsafeMutableRawPointer?, UInt64, UInt64) -> Void = { ctx, received, sent in
        guard let environment = environment(from: ctx) else {
            return
        }
        environment.setEnvironmentValue(
            DataCount(received: received, sent: sent),
            forKey: TunnelEnvironmentKeys.dataCount
        )
    }

    static let setLastErrorCode: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?) -> Void = { ctx, code in
        guard let environment = environment(from: ctx), let code else {
            return
        }
        environment.setEnvironmentValue(
            String(cString: code),
            forKey: TunnelEnvironmentKeys.lastErrorCode
        )
    }

    static let remove: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?) -> Void = { ctx, key in
        guard let environment = environment(from: ctx), let key else {
            return
        }
        environment.removeEnvironmentValue(forKey: String(cString: key))
    }

    private static func environment(from ctx: UnsafeMutableRawPointer?) -> UserDefaultsEnvironment? {
        guard let ctx else {
            return nil
        }
        return Unmanaged<UserDefaultsEnvironment>.fromOpaque(ctx).takeUnretainedValue()
    }
}

private extension Collection where Element == DaemonFeatureFlag {
    var toBitmask: UInt64 {
        var mask: UInt64 = 0
        forEach {
            mask |= UInt64($0.rawValue)
        }
        return mask
    }
}
