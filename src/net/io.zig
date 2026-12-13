// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Readiness-driven socket and TUN I/O with shared descriptors and options.

const std = @import("std");
const core = @import("../core/exports.zig");
const common = @import("io_common.zig");
const backend = @import("io_posix.zig");
const ffi = @import("../c/exports.zig");

pub const testing = common.testing;

pub const Packet = common.Packet;
pub const Packets = common.Packets;
pub const ReadAction = common.ReadAction;

pub const Failure = common.Failure;
pub const TimedTask = common.TimedTask;
pub const Timer = common.Timer;

pub const Error = common.Error;
pub const ReachabilityInfo = common.ReachabilityInfo;
pub const Side = common.Side;
pub const SocketOptions = common.SocketOptions;
pub const Waiter = common.Waiter;

// Native ABI types, independent of the platform's link representation.
pub const FileDescriptor = ffi.io.pp_fd;
pub const LinkDescriptor = backend.LinkDescriptor;
pub const SocketDescriptor = ffi.io.pp_socket_fd;
pub const SocketWrapper = backend.SocketWrapper;
pub const TunDescriptor = backend.TunDescriptor;
pub const TunWrapper = backend.TunWrapper;

pub const SocketAddress = common.SocketAddress;
pub const SocketEndpoint = common.SocketEndpoint;
pub const SocketType = common.SocketType;
pub const Datagram = common.Datagram;

pub const DescriptorPair = union(Side) {
    link: LinkDescriptor,
    tun: TunDescriptor,

    pub fn nativeIO(self: DescriptorPair) backend.POSIXInterface {
        return switch (self) {
            inline else => |descriptor| descriptor.io,
        };
    }
};

pub const WriteWaiter = backend.WriteWaiter;

/// A readiness-driven thread supplies borrowed input to protocol-owned I/O.
/// Removing the receiver wakes and joins the thread before descriptor release.
pub const CallbackTransport = struct {
    const Self = @This();
    pub const Descriptor = DescriptorPair;
    pub const OnReceive = common.PacketReceiveCallback;
    pub const WriteResult = common.PacketWriteResult;

    allocator: std.mem.Allocator,
    descriptor: Descriptor,
    io_lock: core.Mutex = .{},
    readiness: Waiter,
    write_waiter: WriteWaiter = .{},
    receive_thread: ?std.Thread = null,
    stop_receiving: bool = false,
    writes_stopped: bool = false,

    /// Takes descriptor ownership on entry, including allocation failure.
    pub fn create(allocator: std.mem.Allocator, descriptor: Descriptor) std.mem.Allocator.Error!*Self {
        errdefer releaseDescriptor(descriptor);
        const self = try allocator.create(Self);
        errdefer allocator.destroy(self);
        self.* = .{
            .allocator = allocator,
            .descriptor = descriptor,
            .readiness = Waiter.init() orelse return error.OutOfMemory,
        };
        return self;
    }

    pub fn cleanup(self: *Self) void {
        self.stopWrites();
        self.setOnReceive(null, null) catch unreachable;
        self.readiness.deinit();
        self.io_lock.deinit();
        releaseDescriptor(self.descriptor);
        self.allocator.destroy(self);
    }

    pub fn setOnReceive(self: *Self, callback: OnReceive, context: ?*anyopaque) error{ReceiveSetupFailed}!void {
        const receive = callback orelse {
            self.io_lock.lock();
            self.stop_receiving = true;
            self.readiness.wake();
            self.io_lock.unlock();
            if (self.receive_thread) |thread| thread.join();
            self.receive_thread = null;
            return;
        };
        if (self.receive_thread != null) return error.ReceiveSetupFailed;
        self.stop_receiving = false;
        self.receive_thread = std.Thread.spawn(.{}, receivePackets, .{ self, receive, context }) catch return error.ReceiveSetupFailed;
    }

    pub fn stopWrites(self: *Self) void {
        self.io_lock.lock();
        self.writes_stopped = true;
        self.io_lock.unlock();
    }

    pub fn write(self: *Self, bytes: []const u8, destination: ?SocketAddress) WriteResult {
        self.io_lock.lock();
        defer self.io_lock.unlock();
        if (self.writes_stopped) return .failed;
        const native = self.descriptor.nativeIO();
        const size = native.writeCallbackPacket(bytes, destination) catch |err| return switch (err) {
            error.WouldBlock, error.Backpressure => .again,
            error.DatagramDropped => if (self.descriptor == .link) .dropped else .failed,
            else => .failed,
        };
        return if (size == bytes.len) .ok else .failed;
    }

    /// Called with the protocol mutex held. True asks the caller to recheck
    /// the attachment after a wake, since teardown can replace it while waiting.
    pub fn waitForWrite(self: *Self, mutex: *core.Mutex, ready: *core.Condition) bool {
        const native = self.descriptor.nativeIO();
        return self.write_waiter.wait(native, &self.io_lock, mutex, ready);
    }

    const Receive = @typeInfo(OnReceive).optional.child;

    fn receivePackets(self: *Self, receive: Receive, context: ?*anyopaque) void {
        const native = self.descriptor.nativeIO();
        var buffer: [@TypeOf(native).callback_buffer_size]u8 = undefined;
        while (true) {
            self.io_lock.lock();
            self.write_waiter.notifyIfReady(native, &self.io_lock);
            if (self.stop_receiving) {
                self.io_lock.unlock();
                return;
            }
            var address = std.mem.zeroes(SocketAddress);
            const size = native.readPacket(&buffer, &address) catch |err| {
                if (err == error.DatagramDropped) {
                    self.io_lock.unlock();
                    continue;
                }
                if (err == error.WouldBlock) {
                    _ = native.waitForReadiness(false, &self.readiness, &self.io_lock) catch {
                        self.io_lock.unlock();
                        self.reportReceiveFailure(receive, context, -1);
                        return;
                    };
                    self.io_lock.unlock();
                    continue;
                }
                const code = native.callbackErrorCode(err);
                self.io_lock.unlock();
                self.reportReceiveFailure(receive, context, code);
                return;
            } orelse {
                self.io_lock.unlock();
                self.reportReceiveFailure(receive, context, -1);
                return;
            };
            const source = if (self.descriptor == .link) native.packetSource(&address) else null;
            self.io_lock.unlock();
            if (!receive(context, buffer[0..size], source, 0)) return;
        }
    }

    fn reportReceiveFailure(self: *Self, receive: Receive, context: ?*anyopaque, code: i32) void {
        self.io_lock.lock();
        const stopping = self.stop_receiving;
        self.io_lock.unlock();
        if (!stopping) _ = receive(context, &.{}, null, code);
    }

    pub fn releaseDescriptor(descriptor: Descriptor) void {
        switch (descriptor) {
            inline else => |value| value.cleanup(),
        }
    }
};
