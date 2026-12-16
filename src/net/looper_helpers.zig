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

/// A node in `WriteQueue`.
const WriteNode = struct {
    address: ?io.SocketAddress = null,
    storage: [2048]u8 = undefined,
    large: []u8 = &.{},
    data: []u8 = undefined,
    next: ?*WriteNode = null,
};

/// Owned FIFO of packet buffers with partial consumption of the head packet.
/// The queue is not thread-safe; callers must synchronize access.
pub const WriteQueue = struct {
    // Allocate common packet buffers in blocks on first use and as demand grows.
    const Block = struct {
        nodes: [8]WriteNode,
        next: ?*Block,
    };

    allocator: std.mem.Allocator,
    blocks: ?*Block = null,
    available: ?*WriteNode = null,

    // Owned FIFO and partial head progress.
    packets: core.Fifo(WriteNode) = .{},
    offset: usize = 0,

    pub fn init(allocator: std.mem.Allocator) WriteQueue {
        return .{ .allocator = allocator };
    }

    pub fn deinit(self: *WriteQueue) void {
        while (self.blocks) |block| {
            self.blocks = block.next;
            for (&block.nodes) |*node| self.allocator.free(node.large);
            self.allocator.destroy(block);
        }
        self.* = init(self.allocator);
    }

    /// Copies and appends the entire packet batch, or leaves the queue unchanged.
    pub fn append(
        self: *WriteQueue,
        packets: io.Packets,
        destination: ?io.SocketAddress,
    ) std.mem.Allocator.Error!void {
        var batch = try self.copyBatch(packets, destination);
        self.packets.appendQueue(&batch);
    }

    /// A direct write started with an empty queue. Any packets now queued
    /// came from nested submissions and must follow its unsent remainder.
    pub fn prependRemainder(
        self: *WriteQueue,
        packets: io.Packets,
        destination: ?io.SocketAddress,
        offset: usize,
    ) std.mem.Allocator.Error!void {
        std.debug.assert(self.offset == 0 and packets.len > 0 and offset <= packets[0].len);
        var batch = try self.copyBatch(packets, destination);
        batch.appendQueue(&self.packets);
        self.packets = batch;
        self.offset = offset;
    }

    fn copyBatch(
        self: *WriteQueue,
        packets: io.Packets,
        destination: ?io.SocketAddress,
    ) std.mem.Allocator.Error!core.Fifo(WriteNode) {
        var batch = core.Fifo(WriteNode){};
        errdefer {
            while (batch.take()) |node| self.recycle(node);
        }

        for (packets) |packet| {
            const node = try self.acquire();
            errdefer self.recycle(node);
            if (packet.len <= node.storage.len) {
                node.data = node.storage[0..packet.len];
            } else {
                if (packet.len > node.large.len) {
                    const buffer = try self.allocator.alloc(u8, packet.len);
                    self.allocator.free(node.large);
                    node.large = buffer;
                }
                node.data = node.large[0..packet.len];
            }
            @memcpy(node.data, packet);
            node.address = destination;
            batch.append(node);
        }
        return batch;
    }

    /// Returns a borrowed view of the head packet and its current offset.
    pub fn pending(self: *const WriteQueue) ?PendingWrite {
        const first = self.packets.head orelse return null;
        return .{
            .data = first.data,
            .address = first.address,
            .offset = self.offset,
        };
    }

    /// Advances the head packet and returns whether it was fully consumed.
    pub fn advance(self: *WriteQueue, written: usize) bool {
        const first = self.packets.head orelse {
            log.writeAndFailDebug("Ignoring advance on an empty WriteQueue");
            return true;
        };
        const remaining = first.data.len - self.offset;
        if (written > remaining)
            @panic("WriteQueue cannot advance past the pending packet");
        if (written < remaining) {
            self.offset += written;
            return false;
        }

        _ = self.packets.take();
        self.offset = 0;
        self.recycle(first);
        return true;
    }

    fn acquire(self: *WriteQueue) std.mem.Allocator.Error!*WriteNode {
        if (self.available) |node| {
            self.available = node.next;
            return node;
        }
        const block = try self.allocator.create(Block);
        block.next = self.blocks;
        self.blocks = block;
        for (&block.nodes) |*node| node.* = .{};
        for (block.nodes[1..]) |*node| self.recycle(node);
        return &block.nodes[0];
    }

    fn recycle(self: *WriteQueue, node: *WriteNode) void {
        node.next = self.available;
        self.available = node;
    }
};
