// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const local = @import("source").core_logging;
const testing = std.testing;
const allocator = testing.allocator;

const Capture = struct {
    calls: usize = 0,
    fail_at: ?usize = null,
    bytes: std.ArrayList(u8) = .empty,

    fn write(ctx: *anyopaque, bytes: []const u8) !void {
        const self: *Capture = @ptrCast(@alignCast(ctx));
        if (self.fail_at == self.calls) return error.InjectedFailure;
        try self.bytes.appendSlice(allocator, bytes);
        self.calls += 1;
    }

    fn sink(self: *Capture) local.Sink {
        return .{ .context = self, .write = write };
    }
};

test "local logger filters before validating or buffering and copies identity" {
    var logger = try local.LocalLogger.init(allocator, .{});
    defer logger.deinit();
    try testing.expect(!try logger.append(.{ .timestamp_ms = 0, .level = .debug, .message = "\xff" }));
    var message = "hello".*;
    try testing.expect(try logger.append(.{
        .timestamp_ms = 123,
        .level = .info,
        .context = .{ .profile_id = "11111111-1111-1111-1111-111111111111".* },
        .message = &message,
    }));
    message[0] = 'X';
    const snapshot = try logger.snapshot(allocator);
    defer allocator.free(snapshot);
    try testing.expectEqualStrings("123 [info] [11111111-1111-1111-1111-111111111111] hello\n", snapshot);
    try testing.expectError(error.InvalidMessage, logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "\r\n" }));
}

test "local logger preserves history and retries only unacknowledged records" {
    var logger = try local.LocalLogger.init(allocator, .{});
    defer logger.deinit();
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "one" });
    _ = try logger.append(.{ .timestamp_ms = 1, .level = .err, .message = "two" });
    const before = try logger.snapshot(allocator);
    defer allocator.free(before);
    var capture = Capture{ .fail_at = 1 };
    defer capture.bytes.deinit(allocator);
    try testing.expectError(error.InjectedFailure, logger.flush(capture.sink()));
    try testing.expectEqual(@as(usize, 1), capture.calls);
    capture.fail_at = null;
    try logger.flush(capture.sink());
    try testing.expectEqualStrings(before, capture.bytes.items);
    const after = try logger.snapshot(allocator);
    defer allocator.free(after);
    try testing.expectEqualStrings(before, after);
    try testing.expectEqual(@as(usize, 0), logger.pending_bytes);
}

test "local logger bounds bytes and applies live verbosity independently" {
    var logger = try local.LocalLogger.init(allocator, .{ .max_level = .debug, .max_history_bytes = 48, .max_pending_bytes = 48 });
    defer logger.deinit();
    var other = try local.LocalLogger.init(allocator, .{});
    defer other.deinit();
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .debug, .message = "a" });
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "b" });
    try testing.expectError(error.PendingFull, logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "c" }));
    logger.setMaxLevel(.info);
    const snapshot = try logger.snapshot(allocator);
    defer allocator.free(snapshot);
    try testing.expectEqualStrings("0 [info] [GLOBAL] b\n", snapshot);
    var capture = Capture{};
    defer capture.bytes.deinit(allocator);
    try logger.flush(capture.sink());
    try testing.expectEqualStrings(snapshot, capture.bytes.items);
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "c" });
    try logger.flush(capture.sink());
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "d" });
    const evicted = try logger.snapshot(allocator);
    defer allocator.free(evicted);
    try testing.expectEqualStrings("0 [info] [GLOBAL] c\n0 [info] [GLOBAL] d\n", evicted);
    try testing.expectEqual(@as(usize, 0), other.history_bytes);
}

test "local logger file store rotates UTF-8 bytes retains files and resumes" {
    var tmp = testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    try tmp.dir.writeFile(testing.io, .{ .sub_path = "unrelated.log", .data = "keep" });
    var store = try local.FileStore.init(tmp.dir, testing.io, 6, 2);
    const sink = store.sink();
    try sink.write(sink.context, "éé\n"); // Five bytes, not three.
    try sink.write(sink.context, "ab\n");
    try sink.write(sink.context, "oversized\n");
    try testing.expectError(error.FileNotFound, tmp.dir.openFile(testing.io, "partout-0.log", .{}));
    const oversized = try tmp.dir.readFileAlloc(testing.io, "partout-2.log", allocator, .limited(100));
    defer allocator.free(oversized);
    try testing.expectEqualStrings("oversized\n", oversized);
    var resumed = try local.FileStore.init(tmp.dir, testing.io, 6, 2);
    const resumed_sink = resumed.sink();
    try resumed_sink.write(resumed_sink.context, "end\n");
    try testing.expectError(error.FileNotFound, tmp.dir.openFile(testing.io, "partout-1.log", .{}));
    const last = try tmp.dir.readFileAlloc(testing.io, "partout-3.log", allocator, .limited(100));
    defer allocator.free(last);
    try testing.expectEqualStrings("end\n", last);
    const unrelated = try tmp.dir.readFileAlloc(testing.io, "unrelated.log", allocator, .limited(100));
    defer allocator.free(unrelated);
    try testing.expectEqualStrings("keep", unrelated);
}

test "local logger file failure leaves pending data for retry" {
    var tmp = testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    var store = try local.FileStore.init(tmp.dir, testing.io, 100, 2);
    try tmp.dir.deleteFile(testing.io, "partout-0.log");
    try tmp.dir.createDir(testing.io, "partout-0.log", .default_dir);
    var logger = try local.LocalLogger.init(allocator, .{});
    defer logger.deinit();
    _ = try logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "retry" });
    if (logger.flush(store.sink())) |_| return error.ExpectedFailure else |_| {}
    try testing.expect(logger.pending_bytes > 0);
    try tmp.dir.deleteDir(testing.io, "partout-0.log");
    try logger.flush(store.sink());
    const contents = try tmp.dir.readFileAlloc(testing.io, "partout-0.log", allocator, .limited(100));
    defer allocator.free(contents);
    try testing.expectEqualStrings("0 [info] [GLOBAL] retry\n", contents);
}

test "local logger rejects invalid bounds and oversized records without mutation" {
    try testing.expectError(error.InvalidOptions, local.LocalLogger.init(allocator, .{ .max_history_bytes = 0 }));
    var logger = try local.LocalLogger.init(allocator, .{ .max_history_bytes = 20 });
    defer logger.deinit();
    try testing.expectError(error.RecordTooLarge, logger.append(.{ .timestamp_ms = 0, .level = .info, .message = "too long" }));
    try testing.expectEqual(@as(usize, 0), logger.history_bytes);
    try testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    logger.setMaxLevel(.debug);
    try testing.expect(try logger.append(.{ .timestamp_ms = 0, .level = .debug, .message = "" }));
}

test "filtering and partial flushing preserve order across interleaved levels" {
    var logger = try local.LocalLogger.init(allocator, .{ .max_level = .debug });
    defer logger.deinit();
    for (0..100) |index| {
        _ = try logger.append(.{ .timestamp_ms = @intCast(index), .level = if (index % 2 == 0) .info else .debug, .message = "entry" });
    }
    logger.setMaxLevel(.info);
    const expected = try logger.snapshot(allocator);
    defer allocator.free(expected);
    try testing.expectEqual(@as(usize, 50), logger.history.items.len);
    var capture = Capture{ .fail_at = 17 };
    defer capture.bytes.deinit(allocator);
    try testing.expectError(error.InjectedFailure, logger.flush(capture.sink()));
    try testing.expectEqual(@as(usize, 33), logger.pending.items.len);
    capture.fail_at = null;
    try logger.flush(capture.sink());
    try testing.expectEqualStrings(expected, capture.bytes.items);
    try testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    logger.setMaxLevel(.fault);
    try testing.expectEqual(@as(usize, 0), logger.history_bytes);
}
