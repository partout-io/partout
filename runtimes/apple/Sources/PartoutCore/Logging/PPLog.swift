// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension LogContext {
    public static let global = LogContext()
}

/// Logs to the context of a ``Profile``.
public func pp_log_id(
    _ profileId: Profile.ID?,
    _ category: LoggerCategory,
    _ level: LogLevel,
    _ message: @autoclosure () -> String
) {
    let ctx = profileId.map { LogContext(profileId: $0) } ?? .global
    pp_log(ctx, category, level, message())
}

/// Logs to the global context.
public func pp_log_g(
    _ category: LoggerCategory,
    _ level: LogLevel,
    _ message: @autoclosure () -> String
) {
    pp_log(.global, category, level, message())
}

/// Logs to a specific context.
public func pp_log(
    _ ctx: LogContext,
    _ category: LoggerCategory,
    _ level: LogLevel,
    _ message: @autoclosure () -> String
) {
    var context = ctx
    context.category = category.rawValue
    PartoutLogger.shared.appendLog(level, context: context, message: message())
}
