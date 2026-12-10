// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension PartoutLogger {
    public static let redactedValue = "<redacted>"

    public static let malformedValue = "<malformed>"
}

// MARK: - Foundation

extension Data: SensitiveDebugStringConvertible {
    public func debugDescription(withSensitiveData: Bool) -> String {
        withSensitiveData ? "[\(count) bytes, \(toHex())]" : "[\(count) bytes]"
    }
}

extension String: SensitiveDebugStringConvertible {
    public func debugDescription(withSensitiveData: Bool) -> String {
        withSensitiveData ? self : PartoutLogger.redactedValue
    }
}

extension URL: SensitiveDebugStringConvertible {
    public func debugDescription(withSensitiveData: Bool) -> String {
        withSensitiveData ? absoluteString : PartoutLogger.redactedValue
    }
}

// MARK: - LoggableModule

/// Formats modules and builders for logging.
public struct LoggableModule {
    private let summary: String
    private let detailedDescription: () -> String

    public init(_ ctx: LogContext, _ module: Module) {
        summary = "\(module.moduleType):\(module.id)"
        detailedDescription = {
            if let sensitive = module as? SensitiveDebugStringConvertible {
                return sensitive.debugDescription(withSensitiveData: true)
            }
            if let encodable = module as? Encodable {
                return encodable.asJSON(ctx, withSensitiveData: true) ?? PartoutLogger.malformedValue
            }
            return module.moduleType.debugDescription
        }
    }

    public init(_ builder: any ModuleBuilder) {
        summary = "\(builder.moduleType):\(builder.id)"
        detailedDescription = { String(reflecting: builder) }
    }
}

extension LoggableModule: SensitiveDebugStringConvertible {
    public func debugDescription(withSensitiveData: Bool) -> String {
        withSensitiveData ? detailedDescription() : summary
    }
}

// MARK: - Encoder

extension CodingUserInfoKey {
    public static let redactingSensitiveData = CodingUserInfoKey(
        rawValue: "redactingSensitiveData"
    )!
}

extension Encoder {
    public var shouldEncodeSensitiveData: Bool {
        userInfo[.redactingSensitiveData] as? Bool != true
    }
}

extension SensitiveDebugStringConvertible {
    public func encodeSensitiveDescription(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(debugDescription(withSensitiveData: encoder.shouldEncodeSensitiveData))
    }
}

extension Encodable {
    public func asJSON(_ ctx: LogContext, withSensitiveData: Bool, sortingKeys: Bool = false) -> String? {
        do {
            let encoder = JSONEncoder.shared()
            if !withSensitiveData {
                encoder.userInfo = [.redactingSensitiveData: true]
            }
            if sortingKeys {
                encoder.outputFormatting = [.sortedKeys]
            }
            let encoded = try encoder.encode(self)
            return String(data: encoded, encoding: .utf8)
        } catch {
            pp_log(ctx, .runtime, .error, "Unable to translate self to JSON: \(error)")
            return nil
        }
    }
}
