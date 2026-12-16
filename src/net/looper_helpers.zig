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
    block: *WriteQueue.Block,
    data: []u8 = &.{},
    next: ?*WriteNode = null,
};

/// Owned FIFO of packet buffers with partial consumption of the head packet.
/// The queue is not thread-safe; callers must synchronize access.
pub const WriteQueue = struct {
    const retained_blocks = 4;
    const Block = struct {
        nodes: [8]WriteNode,
        free: ?*WriteNode,
        used: usize,
        link: std.DoublyLinkedList.Node,
    };

    allocator: std.mem.Allocator,
    block_count: usize = 0,
    // Only blocks with free slots are linked. Full blocks are owned by their
    // queued nodes until the first slot is recycled.
    available: std.DoublyLinkedList = .{},

    // Owned FIFO and partial head progress.
    packets: core.Fifo(WriteNode) = .{},
    offset: usize = 0,

    pub fn init(allocator: std.mem.Allocator) WriteQueue {
        return .{ .allocator = allocator };
    }

    pub fn deinit(self: *WriteQueue) void {
        while (self.packets.take()) |node| self.recycle(node);
        while (self.available.popFirst()) |link| {
            const block: *Block = @fieldParentPtr("link", link);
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
            node.data = if (packet.len <= node.storage.len)
                node.storage[0..packet.len]
            else
                try self.allocator.alloc(u8, packet.len);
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
        const block: *Block = if (self.available.first) |link|
            @fieldParentPtr("link", link)
        else
            try self.addBlock();
        const node = block.free orelse unreachable;
        block.free = node.next;
        block.used += 1;
        if (block.free == null) self.available.remove(&block.link);
        return node;
    }

    fn addBlock(self: *WriteQueue) std.mem.Allocator.Error!*Block {
        const block = try self.allocator.create(Block);
        block.used = 0;
        block.free = null;
        for (&block.nodes) |*node| {
            node.* = .{ .block = block, .next = block.free };
            block.free = node;
        }
        self.available.prepend(&block.link);
        self.block_count += 1;
        return block;
    }

    fn recycle(self: *WriteQueue, node: *WriteNode) void {
        if (node.data.len > node.storage.len) self.allocator.free(node.data);
        node.data = &.{};

        const block = node.block;
        block.used -= 1;
        if (block.used == 0 and self.block_count > retained_blocks) {
            self.available.remove(&block.link);
            self.block_count -= 1;
            self.allocator.destroy(block);
            return;
        }
        if (block.free == null) self.available.prepend(&block.link);
        node.next = block.free;
        block.free = node;
    }
};
