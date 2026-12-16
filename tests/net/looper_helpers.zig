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

const burst: [32][]const u8 = @splat("packet");
const oversized: [4096]u8 = @splat(42);

test "write queue reuses grown storage without allocating" {
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(failing.allocator());
    defer queue.deinit();

    for (0..3) |_| {
        try queue.append(&burst, null);
        for (burst) |packet| {
            try expectPending(&queue, packet, 0);
            try std.testing.expect(queue.advance(packet.len));
        }
        try std.testing.expect(queue.pending() == null);
        failing.fail_index = failing.alloc_index;
    }
}

test "write queue releases idle blocks during a burst drain and keeps four reusable blocks" {
    var counting = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(counting.allocator());
    defer queue.deinit();

    try queue.append(&burst, null);
    const warm_bytes = counting.allocated_bytes;
    const block_bytes = warm_bytes / 4;
    try queue.append(burst[0..7], null);
    try queue.append(&.{ "boundary", "tail" }, null);
    try std.testing.expectEqual(warm_bytes + 2 * block_bytes, counting.allocated_bytes);

    // Reclaim the first two blocks without waiting for the queue to empty.
    for (0..39) |i| {
        try expectPending(&queue, "packet", 0);
        try std.testing.expect(queue.advance("packet".len));
        try std.testing.expectEqual(@min((i + 1) / 8, 2) * block_bytes, counting.freed_bytes);
    }
    try std.testing.expect(!queue.advance(3));
    try expectPending(&queue, "boundary", 3);
    counting.fail_index = counting.alloc_index;
    try queue.append(&.{"later"}, null);
    try expectPending(&queue, "boundary", 3);
    try std.testing.expect(queue.advance(5));
    try expectPending(&queue, "tail", 0);
    try std.testing.expect(queue.advance(4));
    try expectPending(&queue, "later", 0);
    try std.testing.expect(queue.advance(5));
    try std.testing.expectEqual(warm_bytes, counting.allocated_bytes - counting.freed_bytes);

    try queue.append(&burst, null);
    try std.testing.expectError(error.OutOfMemory, queue.append(&.{"overflow"}, null));
}

test "write queue releases oversized storage only after full consumption and resets destinations" {
    var counting = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(counting.allocator());
    defer queue.deinit();

    try queue.append(&.{&oversized}, std.mem.zeroes(io.SocketAddress));
    try std.testing.expect(!queue.advance(1024));
    try expectPending(&queue, &oversized, 1024);
    try std.testing.expectEqual(0, counting.freed_bytes);
    try std.testing.expect(queue.advance(oversized.len - 1024));
    try std.testing.expectEqual(oversized.len, counting.freed_bytes);
    counting.fail_index = counting.alloc_index;
    try std.testing.expectError(error.OutOfMemory, queue.append(&.{&oversized}, null));
    try queue.append(&.{"small"}, null);
    try expectPending(&queue, "small", 0);
    try std.testing.expect(queue.pending().?.address == null);
}

test "write queue rolls back failed growth with or without a partial head" {
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkRollback, .{false});
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkRollback, .{true});
}

fn checkRollback(allocator: std.mem.Allocator, partial: bool) !void {
    var queue = WriteQueue.init(allocator);
    defer queue.deinit();
    if (partial) {
        try queue.append(&.{"head"}, null);
        try std.testing.expect(!queue.advance(2));
    }

    var batch: [49][]const u8 = @splat("packet");
    batch[32] = &oversized;
    batch[batch.len - 1] = &oversized;
    queue.append(&batch, std.mem.zeroes(io.SocketAddress)) catch |err| {
        if (partial) {
            try expectPending(&queue, "head", 2);
            try std.testing.expect(queue.advance(2));
        }
        try std.testing.expect(queue.pending() == null);
        return err;
    };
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

test "write queue owns UDP payloads and destinations" {
    var address = std.mem.zeroes(io.SocketAddress);
    address.family = 6;
    address.scope_id = 7;
    address.port = 12345;
    var payload = [_]u8{ 1, 2, 3 };
    var packets = [_]io.Datagram{.{ .payload = &payload, .address = address }};
    var queue = WriteQueue.init(std.testing.allocator);
    defer queue.deinit();
    try queue.append(&.{packets[0].payload}, packets[0].address);
    payload[0] = 9;
    packets[0].address.port = 9;
    try std.testing.expectEqualSlices(u8, &.{ 1, 2, 3 }, queue.pending().?.data);
    try std.testing.expectEqual(@as(u16, 12345), queue.pending().?.address.?.port);
    try std.testing.expectEqual(@as(u32, 7), queue.pending().?.address.?.scope_id);
}
