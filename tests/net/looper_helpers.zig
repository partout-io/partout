// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const source = @import("source");
const io = source.net_io;
const queue_mod = source.net_looper_helpers;
const WriteQueue = queue_mod.WriteQueue;

test "write queue preserves FIFO order and partial progress" {
    var queue = WriteQueue.init(std.testing.allocator);
    defer queue.deinit();

    try queue.append(&.{ "abcd", "ef" }, null);
    try expectPending(&queue, "abcd", 0);

    try std.testing.expect(!queue.advance(2));
    try expectPending(&queue, "abcd", 2);

    try queue.append(&.{"gh"}, null);
    try std.testing.expect(queue.advance(2));
    try expectPending(&queue, "ef", 0);
    try std.testing.expect(queue.advance(2));
    try expectPending(&queue, "gh", 0);
    try std.testing.expect(queue.advance(2));
    try std.testing.expect(queue.pending() == null);
}

test "write queue owns packet copies" {
    var queue = WriteQueue.init(std.testing.allocator);
    defer queue.deinit();

    var packet = [_]u8{ 1, 2, 3 };
    try queue.append(&.{&packet}, null);
    packet[0] = 9;

    try expectPending(&queue, &.{ 1, 2, 3 }, 0);
}

test "write queue allocates once per nonempty batch and frees only after its last packet" {
    var counting = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(counting.allocator());
    defer queue.deinit();

    const large: [4097]u8 = @splat(42);
    try queue.append(&.{}, null);
    try std.testing.expectEqual(0, counting.allocations);
    try queue.append(&.{ "abc", "", &large }, null);
    try std.testing.expectEqual(1, counting.allocations);
    try expectPending(&queue, "abc", 0);
    try std.testing.expect(queue.advance(3));
    try expectPending(&queue, "", 0);
    try std.testing.expect(queue.advance(0));
    try std.testing.expect(!queue.advance(4096));

    try queue.append(&.{ "next", "" }, null);
    try std.testing.expectEqual(2, counting.allocations);
    try std.testing.expectEqual(0, counting.deallocations);
    try expectPending(&queue, &large, 4096);
    try std.testing.expect(queue.advance(1));
    try std.testing.expectEqual(1, counting.deallocations);
    try expectPending(&queue, "next", 0);
    try std.testing.expect(queue.advance(4));
    try expectPending(&queue, "", 0);
    try std.testing.expectEqual(1, counting.deallocations);
    try std.testing.expect(queue.advance(0));
    try std.testing.expectEqual(2, counting.deallocations);
    try std.testing.expect(queue.pending() == null);
}

test "write queue releases partially consumed and untouched batches on deinit" {
    var counting = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    {
        var queue = WriteQueue.init(counting.allocator());
        defer queue.deinit();
        try queue.append(&.{ "first", "second" }, null);
        try queue.append(&.{ "third", "fourth" }, null);
        try std.testing.expect(queue.advance(5));
        try std.testing.expect(!queue.advance(2));
        try expectPending(&queue, "second", 2);
    }
    try std.testing.expectEqual(2, counting.deallocations);
    try std.testing.expectEqual(counting.allocated_bytes, counting.freed_bytes);
}

test "write queue remains empty on batch allocation failure" {
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{ .fail_index = 0 });
    var queue = WriteQueue.init(failing.allocator());
    defer queue.deinit();

    try std.testing.expectError(error.OutOfMemory, queue.append(&.{ "one", "two" }, null));
    try std.testing.expect(queue.pending() == null);
}

test "write queue preserves existing partial state after append failure" {
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(failing.allocator());
    defer queue.deinit();

    try queue.append(&.{ "head", "tail" }, null);
    try std.testing.expect(!queue.advance(2));
    failing.fail_index = failing.alloc_index;
    try std.testing.expectError(error.OutOfMemory, queue.append(&.{ "one", "two" }, null));
    try expectPending(&queue, "head", 2);
    try std.testing.expect(queue.advance(2));
    try expectPending(&queue, "tail", 0);
    try std.testing.expect(queue.advance(4));
    try std.testing.expect(queue.pending() == null);
}

test "write queue accepts empty batches and packets" {
    var queue = WriteQueue.init(std.testing.allocator);
    defer queue.deinit();

    try queue.append(&.{}, null);
    try std.testing.expect(queue.pending() == null);

    try queue.append(&.{""}, null);
    try expectPending(&queue, "", 0);
    try std.testing.expect(queue.advance(0));
    try std.testing.expect(queue.pending() == null);
}

fn expectPending(queue: *const WriteQueue, data: []const u8, offset: usize) !void {
    const pending = queue.pending() orelse return error.MissingPendingWrite;
    try std.testing.expectEqualSlices(u8, data, pending.data);
    try std.testing.expectEqual(offset, pending.offset);
}

test "write queue owns UDP payloads and preserves destinations across batches" {
    var address = std.mem.zeroes(io.SocketAddress);
    address.family = 6;
    address.scope_id = 7;
    address.port = 12345;
    var payload = [_]u8{ 1, 2, 3 };
    var queue = WriteQueue.init(std.testing.allocator);
    defer queue.deinit();
    try queue.append(&.{ &payload, "second" }, address);
    payload[0] = 9;
    address.port = 9;
    try queue.append(&.{&payload}, address);

    try expectPending(&queue, &.{ 1, 2, 3 }, 0);
    try std.testing.expectEqual(12345, queue.pending().?.address.?.port);
    try std.testing.expectEqual(7, queue.pending().?.address.?.scope_id);
    try std.testing.expect(queue.advance(3));
    try expectPending(&queue, "second", 0);
    try std.testing.expectEqual(12345, queue.pending().?.address.?.port);
    try std.testing.expect(queue.advance(6));
    try expectPending(&queue, &.{ 9, 2, 3 }, 0);
    try std.testing.expectEqual(9, queue.pending().?.address.?.port);
}
