// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Caller-driven readiness I/O on POSIX and Windows. Ready to use after create(); loopOnce() advances
//! timers and nonblocking packet I/O on the calling thread. Serialize all access.
//! Callbacks may submit writes, resume reads, and manage timers. They must not
//! attach, detach, stop, destroy, or recursively call loopOnce().
//! Owns read storage and copies queued packets; detach/stop/destroy discard
//! pending writes. Read packet views are valid only during on_read.
//! Borrows its caller's mux, including its built-in wake source. The caller owns
//! the mux until after looper destruction and serializes access to both.

const std = @import("std");
const ffi = @import("../c/exports.zig");
const core = @import("../core/exports.zig");
const helpers = @import("looper_helpers.zig");
const io = @import("io.zig");
const io_c = ffi.io;
const log = core.logging;

pub const SubmissionError = helpers.SubmissionError;

pub const Looper = struct {
    pub const Options = helpers.Options;
    pub const AttachArguments = helpers.AttachArguments;
    pub const AttachError = helpers.AttachError;
    pub const DetachError = helpers.DetachError;
    pub const WriteError = helpers.WriteError;

    const retry_delay_ms = 10;
    const Scheduled = struct {
        id: u64,
        deadline_ns: u64,
        task: io.TimedTask,
        ready: bool = false,
        next: ?*Scheduled = null,

        fn hasId(self: *const Scheduled, id: u64) bool {
            return self.id == id;
        }
        fn isReady(self: *const Scheduled, _: void) bool {
            return self.ready;
        }
    };

    allocator: std.mem.Allocator,
    options: Options,
    stopped: bool = false,
    // Protects active stack frames from callback-driven destruction, not threads.
    busy: bool = false,
    attachments: [2]?*Attachment = .{ null, null },
    timers: core.Fifo(Scheduled) = .{},
    next_timer_id: u64 = 1,

    /// Borrows a mux with capacity for LINK and TUN. Its I/O callbacks belong
    /// to this looper until destroy(); the caller retains the mux and wake source.
    pub fn create(
        allocator: std.mem.Allocator,
        options: Options,
    ) helpers.InitError!*Looper {
        const mux = options.mux orelse return error.MuxFailure;
        const self = try allocator.create(Looper);
        self.* = .{ .allocator = allocator, .options = options };
        io_c.pp_mux_set_on_readable(mux, onReadable, self);
        io_c.pp_mux_set_on_writable(mux, onWritable, self);
        return self;
    }

    pub fn destroy(self: *Looper) void {
        if (self.busy) @panic("Looper.destroy() must run outside callbacks");
        self.busy = true;
        self.clear();
        io_c.pp_mux_set_on_readable(self.options.mux, null, null);
        io_c.pp_mux_set_on_writable(self.options.mux, null, null);
        self.allocator.destroy(self);
    }

    /// Zero polls without blocking; null waits for I/O, wake, or the next deadline.
    /// Otherwise waits at most max_wait_ms. Returns false after stop/fatal failure.
    /// Wake readiness returns control to the caller; pp_mux_wait consumes the
    /// mux wake signal. The caller must keep the borrowed mux valid.
    /// Tasks scheduled by callbacks become eligible on the next iteration.
    pub fn loopOnce(self: *Looper, max_wait_ms: ?u32, failure: *?io.Failure) bool {
        if (self.busy) @panic("Looper.loopOnce() must not be reentrant");
        if (self.stopped) return false;
        self.busy = true;
        defer self.busy = false;

        if (self.waitReady(max_wait_ms)) |code| {
            self.clear();
            failure.* = .{ .wait = code };
            return false;
        }
        const now = core.monotonicNs();
        var pending = self.timers.head;
        while (pending) |node| : (pending = node.next) node.ready = node.deadline_ns <= now;
        while (self.timers.removeWhere({}, Scheduled.isReady)) |node| {
            const task = node.task;
            self.allocator.destroy(node);
            task.call();
        }
        for (self.attachments) |maybe_attachment| {
            const attachment = maybe_attachment orelse continue;
            if (attachment.read_retry) |deadline| {
                if (deadline <= now) attachment.read_retry = null;
            }
            if (attachment.write_retry) |deadline| {
                if (deadline <= now) {
                    attachment.write_retry = null;
                    attachment.write_ready = true;
                }
            }
        }

        // Drain outgoing batches before accepting more input. Read TUN first.
        for ([_]io.Side{ .link, .tun }) |side| {
            const attachment = self.attachments[@backingInt(side)] orelse continue;
            if (attachment.write_ready and attachment.write_retry == null) {
                if (self.processWrite(attachment)) |internal_failure| {
                    self.removeAttachment(side, internal_failure);
                    failure.* = internal_failure;
                    return true;
                }
            }
        }
        for ([_]io.Side{ .tun, .link }) |side| {
            const attachment = self.attachments[@backingInt(side)] orelse continue;
            if (attachment.read_ready and attachment.reading and attachment.read_retry == null) {
                if (self.processRead(attachment)) |internal_failure| {
                    self.removeAttachment(side, internal_failure);
                    failure.* = internal_failure;
                    return true;
                }
            }
        }
        return true;
    }

    /// Cancels pending work and cleans up attachments.
    pub fn stop(self: *Looper) error{ReentrantCall}!void {
        if (self.busy) return error.ReentrantCall;
        if (self.stopped) return;
        self.busy = true;
        defer self.busy = false;
        self.clear();
    }

    /// Failed replacement preserves the old task. The token's address is not retained.
    pub fn scheduleTimer(self: *Looper, timer: *io.Timer, delay_ms: u64, task: io.TimedTask) SubmissionError!void {
        if (self.stopped) return error.LooperUnavailable;
        const node = try self.allocator.create(Scheduled);
        node.* = .{ .id = self.next_timer_id, .deadline_ns = deadlineAfter(delay_ms), .task = task };
        self.next_timer_id +%= 1;
        if (self.next_timer_id == 0) self.next_timer_id = 1;
        self.cancelTimer(timer);
        self.timers.append(node);
        timer.id = node.id;
    }

    /// Cancellation is synchronous. An expired token is harmless.
    pub fn cancelTimer(self: *Looper, timer: *io.Timer) void {
        const id = timer.id orelse return;
        if (self.timers.removeWhere(id, Scheduled.hasId)) |node| self.allocator.destroy(node);
        timer.id = null;
    }

    /// Native I/O ownership transfers only after successful attachment.
    pub fn attach(self: *Looper, arguments: AttachArguments) AttachError!void {
        if (self.busy) return error.ReentrantCall;
        if (self.stopped) return error.LooperUnavailable;
        const side = std.meta.activeTag(arguments.pair);
        const buffer_size = switch (side) {
            .link => self.options.link_buf_size,
            .tun => self.options.tun_buf_size,
        };
        if (buffer_size == 0 or self.options.max_read_count == 0 or self.options.max_read_size == 0) return error.InvalidBuffers;
        const slot = &self.attachments[@backingInt(side)];
        if (slot.* != null) return error.SideAlreadyAttached;
        const descriptor = arguments.pair.unwrap();
        if (!io_c.pp_fd_is_valid(descriptor.fd)) {
            log.write(.err, "Looper.attach: Invalid descriptor");
            return error.MuxFailure;
        }
        if (descriptor.fd == io_c.pp_mux_wake_descriptor(self.options.mux)) {
            log.write(.err, "Looper.attach: Descriptor conflicts with mux wake source");
            return error.MuxFailure;
        }
        if (descriptor.io.isUnconnected() and side != .link) {
            log.write(.err, "Looper.attach: Unconnected socket requires the link side");
            return error.MuxFailure;
        }
        for (self.attachments) |other| {
            if (other) |attachment| if (attachment.fd == descriptor.fd) {
                log.write(.err, "Looper.attach: Descriptor already attached");
                return error.MuxFailure;
            };
        }
        if (!io_c.pp_mux_add(self.options.mux, descriptor.fd)) {
            log.write(.err, "Looper.attach: Failed to add descriptor to mux");
            return error.MuxFailure;
        }
        errdefer _ = io_c.pp_mux_delete(self.options.mux, descriptor.fd);
        slot.* = try Attachment.create(self.allocator, side, descriptor, arguments, self.options.max_read_count, buffer_size);
    }

    pub fn detach(self: *Looper, side: io.Side) DetachError!void {
        if (self.busy) return error.ReentrantCall;
        if (self.stopped) return error.LooperUnavailable;
        self.busy = true;
        defer self.busy = false;
        self.removeAttachment(side, null);
    }

    pub fn isAttached(self: *const Looper, side: io.Side) bool {
        return self.attachments[@backingInt(side)] != null;
    }

    pub fn resumeReading(self: *Looper, side: io.Side) error{LooperUnavailable}!void {
        if (self.stopped) return error.LooperUnavailable;
        if (self.attachments[@backingInt(side)]) |attachment| {
            attachment.reading = true;
            attachment.read_retry = null;
        }
    }

    /// Writes to an idle TUN or link socket immediately. Only queued packets need owned copies.
    /// If queue allocation fails, a prefix may already have been delivered.
    /// Losing a partially sent packet to allocation failure also fails the attachment.
    /// Unconnected UDP requires a destination.
    pub fn write(self: *Looper, packets: io.Packets, side: io.Side, destination: ?io.SocketAddress) WriteError!void {
        if (packets.len == 0) return;
        if (self.stopped) return error.LooperUnavailable;
        const attachment = self.attachments[@backingInt(side)] orelse return error.SideNotAttached;
        if (attachment.native_io.isUnconnected() and destination == null) return error.MissingDestination;
        if (attachment.write_failure != null) return;
        const direct = switch (side) {
            .tun => attachment.native_io == .tun,
            .link => attachment.native_io == .socket,
        };
        if (!direct or attachment.writing_direct or attachment.write_retry != null or attachment.write_queue.pending() != null) {
            try attachment.write_queue.append(packets, destination);
            if (attachment.write_retry == null) attachment.write_ready = true;
            return;
        }

        const was_busy = self.busy;
        self.busy = true;
        defer self.busy = was_busy;
        attachment.writing_direct = true;
        defer attachment.writing_direct = false;
        for (packets, 0..) |packet, i| {
            const written = attachment.native_io.writePacket(packet, 0, destination) catch |err| {
                switch (err) {
                    error.DatagramDropped => continue,
                    error.WouldBlock, error.Backpressure => {
                        try attachment.write_queue.prependRemainder(packets[i..], destination, 0);
                        attachment.write_ready = false;
                        if (err == error.Backpressure) self.deferWrite(attachment);
                    },
                    else => {
                        // Report the original error outside the submitting callback.
                        attachment.failWrite(err);
                    },
                }
                return;
            };
            if (written == packet.len) continue;
            attachment.write_queue.prependRemainder(packets[i..], destination, written) catch |err| {
                // A later packet must never follow a truncated stream frame.
                if (written > 0) attachment.failWrite(err);
                return err;
            };
            attachment.write_ready = true;
            return;
        }
    }

    /// Makes one nonblocking drain attempt without invoking read, timer or failure callbacks.
    /// The caller may detach afterwards even if writes fail or remain blocked.
    pub fn flushWrites(self: *Looper, side: io.Side) DetachError!?io.Failure {
        if (self.busy) return error.ReentrantCall;
        if (self.stopped) return error.LooperUnavailable;
        self.busy = true;
        defer self.busy = false;
        const attachment = self.attachments[@backingInt(side)] orelse return null;
        return self.processWrite(attachment);
    }

    fn deferWrite(self: *Looper, attachment: *Attachment) void {
        const deadline = deadlineAfter(retry_delay_ms);
        attachment.write_retry = deadline;
        const opposite: io.Side = if (attachment.side == .link) .tun else .link;
        if (self.attachments[@backingInt(opposite)]) |other| {
            if (other.reading and other.read_retry == null) other.read_retry = deadline;
        }
    }

    fn processWrite(self: *Looper, attachment: *Attachment) ?io.Failure {
        if (attachment.write_failure) |failure| return failure;
        defer attachment.write_ready = false;
        while (attachment.write_queue.pending()) |pending| {
            const written = attachment.native_io.writePacket(pending.data, pending.offset, pending.address) catch |err| {
                switch (err) {
                    error.WouldBlock => return null,
                    error.Backpressure => {
                        self.deferWrite(attachment);
                        return null;
                    },
                    else => {
                        if (err == error.DatagramDropped) {
                            _ = attachment.write_queue.advance(pending.data.len - pending.offset);
                            continue;
                        }
                        return attachment.ioFailure(err);
                    },
                }
            };
            if (!attachment.write_queue.advance(written) and written == 0) {
                // A zero-byte stream write must not monopolize this iteration.
                return null;
            }
        }
        return null;
    }

    fn processRead(self: *Looper, attachment: *Attachment) ?io.Failure {
        const result = attachment.readPackets(self.options.max_read_size);
        defer @memset(attachment.read_packets[0..result.count], &.{});
        var action: io.ReadAction = .keep;
        if (result.count > 0) {
            if (attachment.on_read) |callback| {
                const addresses = if (attachment.read_addresses) |values| values[0..result.count] else null;
                action = callback.call(attachment.read_packets[0..result.count], addresses) catch |err| return .{ .user = err };
            }
        }
        if (result.failure) |failure| return failure;
        if (action == .pause) attachment.reading = false;
        return null;
    }

    fn deadlineAfter(delay_ms: u64) u64 {
        return core.monotonicNs() +| (delay_ms *| std.time.ns_per_ms);
    }

    fn waitReady(self: *Looper, max_wait_ms: ?u32) ?c_int {
        const now_ns = core.monotonicNs();
        var deadline_ns: u64 = if (max_wait_ms) |ms| now_ns +| (@as(u64, ms) * std.time.ns_per_ms) else std.math.maxInt(u64);
        var timer = self.timers.head;
        while (timer) |node| : (timer = node.next) deadline_ns = @min(deadline_ns, node.deadline_ns);
        for (self.attachments) |maybe_attachment| {
            const attachment = maybe_attachment orelse continue;
            attachment.read_ready = false;
            if (attachment.read_retry) |ns| deadline_ns = @min(deadline_ns, ns);
            if (attachment.write_retry) |ns| deadline_ns = @min(deadline_ns, ns);
            if (attachment.write_ready and attachment.write_retry == null) deadline_ns = now_ns;
            attachment.native_io.setEventMask(
                attachment.reading and attachment.read_retry == null,
                attachment.write_queue.pending() != null and attachment.write_retry == null,
            ) catch return attachment.native_io.lastErrorCode();
            _ = io_c.pp_mux_set_read(self.options.mux, attachment.fd, attachment.reading and attachment.read_retry == null);
            _ = io_c.pp_mux_set_write(self.options.mux, attachment.fd, attachment.write_queue.pending() != null and attachment.write_retry == null);
        }
        const remaining_ns = deadline_ns -| now_ns;
        const timeout_ms: c_int = if (deadline_ns == std.math.maxInt(u64)) -1 else @intCast(@min(std.math.maxInt(c_int), remaining_ns / std.time.ns_per_ms + @intFromBool(remaining_ns % std.time.ns_per_ms != 0)));
        var code: c_int = 0;
        if (io_c.pp_mux_wait(self.options.mux, timeout_ms, &code) < 0) return code;
        for (self.attachments) |maybe_attachment| {
            const attachment = maybe_attachment orelse continue;
            if (attachment.read_ready or attachment.write_ready) {
                attachment.native_io.resetEvents() catch return attachment.native_io.lastErrorCode();
            }
        }
        return null;
    }

    fn onReadable(context: ?*anyopaque, fd: io.FileDescriptor) callconv(.c) void {
        const self: *Looper = @ptrCast(@alignCast(context.?));
        for (self.attachments) |maybe_attachment| {
            if (maybe_attachment) |attachment| if (attachment.fd == fd) {
                attachment.read_ready = true;
            };
        }
    }

    fn onWritable(context: ?*anyopaque, fd: io.FileDescriptor) callconv(.c) void {
        const self: *Looper = @ptrCast(@alignCast(context.?));
        for (self.attachments) |maybe_attachment| {
            if (maybe_attachment) |attachment| if (attachment.fd == fd) {
                attachment.write_ready = true;
            };
        }
    }

    // All callers hold the reentrancy guard, including while cancelling writes.
    fn removeAttachment(self: *Looper, side: io.Side, failure: ?io.Failure) void {
        const slot = &self.attachments[@backingInt(side)];
        const attachment = slot.* orelse return;
        slot.* = null;
        _ = io_c.pp_mux_delete(self.options.mux, attachment.fd);
        if (failure) |reason| if (attachment.on_failure) |callback| callback.call(reason);
        attachment.native_io.cleanup();
        attachment.write_queue.deinit();
        self.allocator.free(attachment.read_bytes);
        self.allocator.free(attachment.read_packets);
        if (attachment.read_addresses) |addresses| self.allocator.free(addresses);
        self.allocator.destroy(attachment);
    }

    fn clear(self: *Looper) void {
        self.stopped = true;
        while (self.timers.take()) |node| self.allocator.destroy(node);
        self.removeAttachment(.link, null);
        self.removeAttachment(.tun, null);
    }

    const Attachment = struct {
        side: io.Side,
        fd: io.FileDescriptor,
        native_io: io.NativeInterface,
        on_read: ?helpers.OnRead,
        on_failure: ?helpers.OnFailure,
        read_bytes: []u8,
        buffer_size: usize,
        read_packets: []io.Packet,
        read_addresses: ?[]io.SocketAddress,
        write_queue: helpers.WriteQueue,
        reading: bool = true,
        read_ready: bool = false,
        write_ready: bool = false,
        writing_direct: bool = false,
        write_failure: ?io.Failure = null,
        read_retry: ?u64 = null,
        write_retry: ?u64 = null,

        fn create(allocator: std.mem.Allocator, side: io.Side, descriptor: io.NativeDescriptor, arguments: AttachArguments, max_read_count: usize, buffer_size: usize) std.mem.Allocator.Error!*Attachment {
            // Keep each side's pool within 1 MiB, with at least one full-size packet.
            const count = @min(max_read_count, @max(1, 1024 * 1024 / buffer_size));
            const size = std.math.mul(usize, count, buffer_size) catch return error.OutOfMemory;
            const bytes = try allocator.alloc(u8, size);
            errdefer allocator.free(bytes);
            const packets = try allocator.alloc(io.Packet, count);
            errdefer allocator.free(packets);
            const addresses = if (descriptor.io.isUnconnected()) try allocator.alloc(io.SocketAddress, count) else null;
            errdefer if (addresses) |values| allocator.free(values);
            const self = try allocator.create(Attachment);
            self.* = .{
                .side = side,
                .fd = descriptor.fd,
                .native_io = descriptor.io,
                .on_read = arguments.on_read,
                .on_failure = arguments.on_failure,
                .read_bytes = bytes,
                .buffer_size = buffer_size,
                .read_packets = packets,
                .read_addresses = addresses,
                .write_queue = helpers.WriteQueue.init(allocator),
            };
            return self;
        }

        const ReadResult = struct {
            count: usize = 0,
            failure: ?io.Failure = null,
        };

        fn readPackets(self: *Attachment, max_size: usize) ReadResult {
            var result = ReadResult{};
            var size: usize = 0;
            // Discarded datagrams also count against the attempt budget.
            for (0..self.read_packets.len) |_| {
                const start = result.count * self.buffer_size;
                const buffer = self.read_bytes[start..][0..self.buffer_size];
                var address: io.SocketAddress = undefined;
                const count = self.native_io.readPacket(buffer, &address) catch |err| {
                    if (err == error.DatagramDropped) continue;
                    // The read callback may perform I/O and overwrite the native error.
                    if (err != error.WouldBlock) result.failure = self.ioFailure(err);
                    break;
                } orelse break;

                self.read_packets[result.count] = buffer[0..count];
                if (self.read_addresses) |addresses| addresses[result.count] = address;
                result.count += 1;
                size += count;
                if (size >= max_size) break;
            }
            return result;
        }

        fn failWrite(self: *Attachment, cause: io.Error) void {
            self.write_failure = self.ioFailure(cause);
            self.write_ready = true;
        }

        fn ioFailure(self: *const Attachment, cause: io.Error) io.Failure {
            return .{ .io = .{
                .side = self.side,
                .cause = cause,
                .code = if (cause == error.LibcFailure)
                    self.native_io.lastErrorCode()
                else
                    null,
            } };
        }
    };
};
