// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const ffi = @import("../c/exports.zig");
const core = @import("../core/exports.zig");
const io = @import("io.zig");
const io_c = ffi.io;
const log = core.logging;

// FIXME: ###, Abuse of anyerror in callbacks

pub const Options = struct {
    /// Borrows the caller's mux, which must outlive the looper.
    mux: io_c.pp_mux,
    link_buf_size: usize = 64 * 1024,
    tun_buf_size: usize = 64 * 1024,
    max_read_size: usize = 256 * 1024,
    max_read_count: usize = 128,
};

/// Invoked on read events from either looper side. Payloads and addresses are
/// borrowed until the callback returns. Unconnected UDP supplies one source
/// address per packet, in the same order; connected sockets and TUN supply null.
pub const OnRead = struct {
    context: ?*anyopaque = null,
    callback: *const fn (
        ?*anyopaque,
        io.Packets,
        ?[]const io.SocketAddress,
    ) anyerror!io.ReadAction,

    pub fn call(
        self: OnRead,
        packets: io.Packets,
        addresses: ?[]const io.SocketAddress,
    ) anyerror!io.ReadAction {
        return self.callback(self.context, packets, addresses);
    }
};

/// Invoked on any failure event.
pub const OnFailure = struct {
    context: ?*anyopaque = null,
    callback: *const fn (?*anyopaque, io.Failure) void,

    pub fn call(self: OnFailure, failure: io.Failure) void {
        self.callback(self.context, failure);
    }
};

/// The arguments to attach a side of the looper.
pub const AttachArguments = struct {
    pair: io.DescriptorPair,
    /// If absent, incoming data is read and discarded.
    on_read: ?OnRead = null,
    on_failure: ?OnFailure = null,
};

pub const InitError = std.mem.Allocator.Error || error{MuxFailure};

pub const SubmissionError = std.mem.Allocator.Error || error{LooperUnavailable};

pub const AttachError = SubmissionError || error{
    InvalidBuffers,
    MuxFailure,
    SideAlreadyAttached,
    ReentrantCall,
};

pub const DetachError = error{ LooperUnavailable, ReentrantCall };

pub const WriteError = SubmissionError || error{
    SideNotAttached,
    InvalidBuffers,
    MissingDestination,
};

/// Borrowed packet and the number of bytes already written.
pub const PendingWrite = struct {
    address: ?io.SocketAddress = null,
    data: []const u8,
    offset: usize,
};

/// Like a C struct with a flexible array member, WriteBatch has a fixed-size
/// header followed by variable-size data in the same allocation. This example
/// shows a new batch containing the packets "abc" and "de". The header
/// field order is illustrative. Zig determines the actual order and padding.
///
///     ┌─────────────────────────────────────────┐◄──┐
///     │ WriteBatch header                       │   │
///     │   address       UDP destination or null │   │
///     │   storage.ptr ──────────────────────────┼───┘
///     │   storage.len   Total allocation bytes  │
///     │   lengths.ptr ──────────────────────────┼───┐
///     │   lengths.len   2 remaining packets     │   │
///     │   packet_start  Byte offset to "abc"    │   │
///     │   next ─────────────────────────────────┼───┼──► Next batch or null
///     ├─────────────────────────────────────────┤   │
///     │   3 (usize)                             │◄──┘
///     │   2 (usize)                             │
///     ├─────────────────────────────────────────┤
///     │   a b c                                 │◄── storage.ptr + packet_start
///     │   d e                                   │
///     └─────────────────────────────────────────┘
///
/// A partial write only advances `WriteQueue.offset` within the current packet.
/// Once "abc" is consumed, `lengths` shrinks from [3, 2] to [2] and
/// `packet_start` advances by three bytes to "de". No bytes move.
/// `storage` still spans the entire allocation so it can be freed in one call.
const WriteBatch = struct {
    // The cast to *WriteBatch also checks that this alignment suffices for the header.
    const storage_alignment = @alignOf(usize);

    address: ?io.SocketAddress,
    storage: []align(storage_alignment) u8,
    lengths: []const usize,
    packet_start: usize,
    next: ?*WriteBatch = null,

    fn create(
        allocator: std.mem.Allocator,
        packets: io.Packets,
        address: ?io.SocketAddress,
    ) std.mem.Allocator.Error!*WriteBatch {
        const lengths_size = std.math.mul(usize, packets.len, @sizeOf(usize)) catch return error.OutOfMemory;
        const payload_start = std.math.add(usize, @sizeOf(WriteBatch), lengths_size) catch return error.OutOfMemory;
        var size = payload_start;
        for (packets) |packet| {
            size = std.math.add(usize, size, packet.len) catch return error.OutOfMemory;
        }

        const storage = try allocator.alignedAlloc(u8, .fromByteUnits(storage_alignment), size);
        const batch: *WriteBatch = @ptrCast(storage.ptr);
        const lengths: []usize = std.mem.bytesAsSlice(usize, storage[@sizeOf(WriteBatch)..payload_start]);

        var unwritten = storage[payload_start..];
        for (packets, 0..) |packet, i| {
            lengths[i] = packet.len;
            @memcpy(unwritten[0..packet.len], packet);
            unwritten = unwritten[packet.len..];
        }

        batch.* = .{
            .address = address,
            .storage = storage,
            .lengths = lengths,
            .packet_start = payload_start,
        };
        return batch;
    }

    fn destroy(self: *WriteBatch, allocator: std.mem.Allocator) void {
        allocator.free(self.storage);
    }

    fn firstPacket(self: *const WriteBatch) []const u8 {
        const end = self.packet_start + self.lengths[0];
        return self.storage[self.packet_start..end];
    }

    fn consumePacket(self: *WriteBatch) void {
        self.packet_start += self.lengths[0];
        self.lengths = self.lengths[1..];
    }

    fn isEmpty(self: *const WriteBatch) bool {
        // Empty packets still have a length entry.
        return self.lengths.len == 0;
    }
};

/// Owned FIFO of packet buffers with partial consumption of the head packet.
/// The queue is not thread-safe; callers must synchronize access.
pub const WriteQueue = struct {
    allocator: std.mem.Allocator,

    batches: core.Fifo(WriteBatch) = .{},
    // Only the first packet of the first batch can be partially written.
    offset: usize = 0,

    pub fn init(allocator: std.mem.Allocator) WriteQueue {
        return .{ .allocator = allocator };
    }

    pub fn deinit(self: *WriteQueue) void {
        while (self.batches.take()) |batch| batch.destroy(self.allocator);
        self.offset = 0;
    }

    /// Copies and appends the entire packet batch, or leaves the queue unchanged.
    pub fn append(
        self: *WriteQueue,
        packets: io.Packets,
        destination: ?io.SocketAddress,
    ) std.mem.Allocator.Error!void {
        if (packets.len == 0) return;
        const batch = try WriteBatch.create(self.allocator, packets, destination);
        self.batches.append(batch);
    }

    /// Returns a borrowed view of the head packet and its current offset.
    pub fn pending(self: *const WriteQueue) ?PendingWrite {
        const batch = self.batches.head orelse return null;
        return .{
            .data = batch.firstPacket(),
            .address = batch.address,
            .offset = self.offset,
        };
    }

    /// Advances the head packet and returns whether it was fully consumed.
    pub fn advance(self: *WriteQueue, written: usize) bool {
        const batch = self.batches.head orelse {
            log.writeAndFailDebug("Ignoring advance on an empty WriteQueue");
            return true;
        };
        const remaining = batch.firstPacket().len - self.offset;
        if (written > remaining)
            @panic("WriteQueue cannot advance past the pending packet");
        if (written < remaining) {
            self.offset += written;
            return false;
        }

        self.offset = 0;
        batch.consumePacket();
        if (batch.isEmpty()) {
            _ = self.batches.take();
            batch.destroy(self.allocator);
        }
        return true;
    }
};
