// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const partout_c = @import("partout_c");
const source = @import("source");
const api = source.core.api;

const debug_log_options: api.LogOptions = .{
    .format = "%m",
    .max_level = .debug,
    .max_size = 5 * 1024 * 1024,
    .max_buffered_lines = 1000,
    .max_history_bytes = 256 * 1024,
    .max_pending_bytes = 256 * 1024,
};
const ffi = source.ffi;

const logging = source.core_logging;
const io_c = ffi.io;
const resolver = source.net_resolver;
const PlatformDNS = resolver.PlatformDNS;
const ReachabilityInfo = source.net_io.ReachabilityInfo;

const CapturingLogger = struct {
    var message: [256]u8 = undefined;
    var message_len: usize = 0;

    fn log(_: ?*anyopaque, _: c_int, _: ?*const partout_c.partout_log_context, raw_message: [*:0]const u8) callconv(.c) void {
        const value = std.mem.span(raw_message);
        message_len = @min(value.len, message.len);
        @memcpy(message[0..message_len], value[0..message_len]);
    }

    fn lastMessage() []const u8 {
        return message[0..message_len];
    }
};

test "DNS resolver times out and caps abandoned queries" {
    const HangingResolver = struct {
        var release = std.atomic.Value(bool).init(false);

        fn resolve(
            _: [:0]const u8,
            _: bool,
            _: ?*const ReachabilityInfo,
            _: *io_c.pp_dns_result,
        ) c_int {
            while (!release.load(.acquire)) std.Thread.yield() catch {};
            return -1;
        }
    };

    const allocator = std.testing.allocator;
    const max_pending_queries = resolver.testing.maxPendingQueries;
    var dns = PlatformDNS.init();
    logging.init(debug_log_options, false, CapturingLogger.log, null);
    defer logging.deinit();
    HangingResolver.release.store(false, .release);
    defer {
        HangingResolver.release.store(true, .release);
        while (resolver.testing.pendingCount() != 0) std.Thread.yield() catch {};
    }

    for (0..max_pending_queries) |_| {
        try std.testing.expectError(error.Timeout, resolver.testing.resolveWith(
            &dns,
            allocator,
            "example.com",
            .empty,
            null,
            1,
            HangingResolver.resolve,
        ));
    }
    try std.testing.expectEqualStrings(
        "DNS resolution timed out for <redacted>",
        CapturingLogger.lastMessage(),
    );
    try std.testing.expectEqual(max_pending_queries, resolver.testing.pendingCount());
    try std.testing.expectError(error.Timeout, resolver.testing.resolveWith(
        &dns,
        allocator,
        "example.com",
        .empty,
        null,
        1,
        HangingResolver.resolve,
    ));
    try std.testing.expectEqual(max_pending_queries, resolver.testing.pendingCount());

    HangingResolver.release.store(true, .release);
    while (resolver.testing.pendingCount() != 0) std.Thread.yield() catch {};
    try std.testing.expectError(error.ResolutionFailure, resolver.testing.resolveWith(
        &dns,
        allocator,
        "example.com",
        .empty,
        null,
        100,
        HangingResolver.resolve,
    ));
    try std.testing.expectEqual(@as(usize, 0), resolver.testing.pendingCount());
}
