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

test "write queue retains oversized buffers and resets destinations" {
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    var queue = WriteQueue.init(failing.allocator());
    defer queue.deinit();

    try queue.append(&.{&oversized}, std.mem.zeroes(io.SocketAddress));
    try std.testing.expect(queue.advance(oversized.len));
    failing.fail_index = failing.alloc_index;
    try queue.append(&.{oversized[0..3000]}, null);
    try expectPending(&queue, oversized[0..3000], 0);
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

    var batch = burst;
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
