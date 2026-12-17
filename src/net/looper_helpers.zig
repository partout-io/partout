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

/// Helps storing a pending write without copying the
/// original buffer to a partial buffer.
pub const PendingWrite = struct {
    address: ?io.SocketAddress = null,
    data: []const u8,
    offset: usize,
};

/// One aligned allocation holds the header, packet lengths and packed payloads.
/// The slices advance together while allocation_len stays fixed for cleanup.
const WriteBatch = struct {
    address: ?io.SocketAddress,
    allocation_len: usize,
    lengths: []const usize,
    payloads: []const u8,
    next: ?*WriteBatch = null,

    fn create(allocator: std.mem.Allocator, packets: io.Packets, address: ?io.SocketAddress) std.mem.Allocator.Error!*WriteBatch {
        const table_size = std.math.mul(usize, packets.len, @sizeOf(usize)) catch return error.OutOfMemory;
        const payload_start = std.math.add(usize, @sizeOf(WriteBatch), table_size) catch return error.OutOfMemory;
        var size = payload_start;
        for (packets) |packet| {
            size = std.math.add(usize, size, packet.len) catch return error.OutOfMemory;
        }

        const bytes = try allocator.alignedAlloc(u8, .of(WriteBatch), size);
        const batch: *WriteBatch = @ptrCast(bytes.ptr);
        const lengths = std.mem.bytesAsSlice(usize, bytes[@sizeOf(WriteBatch)..payload_start]);
        var cursor = payload_start;
        for (packets, lengths) |packet, *length| {
            length.* = packet.len;
            @memcpy(bytes[cursor..][0..packet.len], packet);
            cursor += packet.len;
        }
        batch.* = .{
            .address = address,
            .allocation_len = size,
            .lengths = lengths,
            .payloads = bytes[payload_start..],
        };
        return batch;
    }

    fn destroy(self: *WriteBatch, allocator: std.mem.Allocator) void {
        const bytes: [*]align(@alignOf(WriteBatch)) u8 = @ptrCast(self);
        allocator.free(bytes[0..self.allocation_len]);
    }

    fn data(self: *const WriteBatch) []const u8 {
        return self.payloads[0..self.lengths[0]];
    }
};

/// Owned FIFO of packet buffers with partial consumption of the head packet.
/// The queue is not thread-safe; callers must synchronize access.
pub const WriteQueue = struct {
    allocator: std.mem.Allocator,

    // Owned FIFO and partial head progress.
    batches: core.Fifo(WriteBatch) = .{},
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
        self.batches.append(try WriteBatch.create(self.allocator, packets, destination));
    }

    /// Returns a borrowed view of the head packet and its current offset.
    pub fn pending(self: *const WriteQueue) ?PendingWrite {
        const first = self.batches.head orelse return null;
        return .{
            .data = first.data(),
            .address = first.address,
            .offset = self.offset,
        };
    }

    /// Advances the head packet and returns whether it was fully consumed.
    pub fn advance(self: *WriteQueue, written: usize) bool {
        const first = self.batches.head orelse {
            log.writeAndFailDebug("Ignoring advance on an empty WriteQueue");
            return true;
        };
        const remaining = first.data().len - self.offset;
        if (written > remaining)
            @panic("WriteQueue cannot advance past the pending packet");
        if (written < remaining) {
            self.offset += written;
            return false;
        }

        self.offset = 0;
        first.payloads = first.payloads[first.lengths[0]..];
        first.lengths = first.lengths[1..];
        if (first.lengths.len == 0) {
            _ = self.batches.take();
            first.destroy(self.allocator);
        }
        return true;
    }
};
