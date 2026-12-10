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
    let ctx = LogContext(category: category.rawValue, profileId: profileId)
    pp_log(ctx, nil, level, message())
}

/// Logs to the global context.
public func pp_log_g(
    _ category: LoggerCategory,
    _ level: LogLevel,
    _ message: @autoclosure () -> String
) {
    let ctx = LogContext(category: category.rawValue)
    pp_log(ctx, nil, level, message())
}

/// Logs to a specific context.
public func pp_log(
    _ ctx: LogContext,
    _ category: LoggerCategory?,
    _ level: LogLevel,
    _ message: @autoclosure () -> String
) {
    var ctxCopy = ctx
    if let category {
        ctxCopy.category = category.rawValue
    }
    PartoutLogger.shared.appendLog(level, context: ctxCopy, message: message())
}
