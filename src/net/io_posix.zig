// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Readiness-driven socket/TUN I/O for POSIX and Windows.

const std = @import("std");
const builtin = @import("builtin");
const ffi = @import("../c/exports.zig");
const core = @import("../core/exports.zig");
const io_mod = @This();
const api = core.api;
const log = core.logging;
const util = core.util;
const io_c = ffi.io;

/// Single binary data packet.
pub const Packet = []const u8;
/// Slice of packets.
pub const Packets = []const Packet;

/// Whether to continue reading or pause until the consumer resumes reads.
pub const ReadAction = enum {
    keep,
    pause,
};

pub const Error = std.mem.Allocator.Error || error{
    Backpressure,
    /// An unconnected UDP packet failed; the socket remains usable.
    DatagramDropped,
    EndOfStream,
    InvalidAddressFamily,
    InvalidOffset,
    InvalidSocketMode,
    /// A native operation failed; the corresponding last-error code is available.
    LibcFailure,
    MissingDestination,
    WouldBlock,
};

/// Deferred readiness, system, side I/O, or consumer callback failure.
pub const Failure = union(enum) {
    wait: c_int,
    system: Error,
    io: struct {
        side: Side,
        cause: Error,
        code: ?c_int,
    },
    user: anyerror,
};

/// Infallible callback for delayed execution. The owner handles failures.
pub const TimedTask = struct {
    context: ?*anyopaque = null,
    callback: *const fn (?*anyopaque) void,

    pub fn call(self: TimedTask) void {
        self.callback(self.context);
    }
};

/// Identity of one replaceable delayed task. The scheduler does not retain
/// this value's address; callers may store it inline with their state.
pub const Timer = struct {
    id: ?u64 = null,
};

pub const Datagram = struct { payload: []const u8, address: SocketAddress };
pub const ReachabilityInfo = io_c.pp_reachability;
pub const SocketAddress = io_c.pp_socket_address;
pub const SocketType = api.SocketType;

pub const Side = enum {
    link,
    tun,
};

const IPAddressError = error{ InvalidEndpoint, NoSpaceLeft };
const SocketAddressError = error{InvalidEndpoint};

/// Resolved peer address and transport, copied by value across queue boundaries.
pub const SocketEndpoint = struct {
    address: SocketAddress,
    type: api.IPSocketType,

    pub fn init(endpoint: api.ExtendedEndpoint) SocketAddressError!SocketEndpoint {
        return .{
            .address = try socketAddress(endpoint),
            .type = endpoint.proto.socket_type,
        };
    }

    pub fn plainSocketType(self: SocketEndpoint) SocketType {
        return switch (self.type) {
            .udp, .udp4, .udp6 => .udp,
            .tcp, .tcp4, .tcp6 => .tcp,
        };
    }

    /// Returns a textual IP borrowed from buffer, for tunnel settings and logging.
    pub fn ipAddress(self: SocketEndpoint, buffer: []u8) IPAddressError!api.Address {
        const bytes = self.address.address;
        return switch (self.address.family) {
            4 => .{
                .raw = try std.fmt.bufPrint(
                    buffer,
                    "{d}.{d}.{d}.{d}",
                    .{ bytes[0], bytes[1], bytes[2], bytes[3] },
                ),
                .family = .v4,
            },
            6 => blk: {
                const ip = std.Io.net.Ip6Address.Unresolved{
                    .bytes = bytes,
                    .interface_name = null,
                };
                const text = if (self.address.scope_id == 0)
                    try std.fmt.bufPrint(buffer, "{f}", .{ip})
                else
                    try std.fmt.bufPrint(buffer, "{f}%{d}", .{ ip, self.address.scope_id });
                break :blk .{
                    .raw = text,
                    .family = .v6,
                };
            },
            else => error.InvalidEndpoint,
        };
    }
};

pub const SocketOptions = struct {
    /// Used only for unconnected UDP. Enabling both prefers dual-stack, with IPv4 fallback when IPv6 is unsupported.
    ipv4: bool = true,
    ipv6: bool = true,
    port: u16 = 0,
    timeout_ms: c_int = 0,
    buf_size: c_int = 0,
    reachability: ?io_c.pp_reachability = null,
    configure: io_c.pp_socket_configure = null,
    configure_ctx: ?*anyopaque = null,
};

fn socketProto(endpoint: api.ExtendedEndpoint) io_c.pp_socket_proto {
    return switch (endpoint.plainSocketType()) {
        .udp => io_c.PPSocketProtoUDP,
        .tcp => io_c.PPSocketProtoTCP,
    };
}

fn reachabilityNone() io_c.pp_reachability {
    var reachability = std.mem.zeroes(io_c.pp_reachability);
    reachability.reachable = false;
    return reachability;
}

/// Converts a resolved endpoint; hostnames and named IPv6 zones must be resolved first.
fn socketAddress(endpoint: api.ExtendedEndpoint) SocketAddressError!SocketAddress {
    var text = endpoint.address;
    var scope: u32 = 0;
    if (std.mem.lastIndexOfScalar(u8, text, '%')) |index| {
        scope = std.fmt.parseInt(u32, text[index + 1 ..], 10) catch return error.InvalidEndpoint;
        text = text[0..index];
    }
    const parsed = std.Io.net.IpAddress.parse(text, endpoint.proto.port) catch return error.InvalidEndpoint;
    var result = std.mem.zeroes(SocketAddress);
    result.port = endpoint.proto.port;
    switch (parsed) {
        .ip4 => |value| {
            if (text.len != endpoint.address.len) return error.InvalidEndpoint;
            result.family = 4;
            @memcpy(result.address[0..4], &value.bytes);
        },
        .ip6 => |value| {
            result.family = 6;
            result.address = value.bytes;
            result.scope_id = scope;
        },
    }
    return result;
}

/// Shared readiness wake. Callers serialize access with their I/O lock;
/// wait() releases that lock while blocking and reacquires it before returning.
pub const Waiter = struct {
    pub const Error = error{WaitFailed};

    mux: io_c.pp_mux,
    pending: usize = 0,
    pollers: core.Drainer = .{},
    waking: bool = false,
    released: bool = false,

    pub fn init() ?Waiter {
        return .{ .mux = io_c.pp_mux_create(1) orelse return null };
    }

    pub fn wake(self: *Waiter) void {
        if (self.pollers.in_flight != 0 and !self.waking) {
            self.waking = true;
            _ = io_c.pp_mux_wake(self.mux);
        }
    }

    pub fn deinit(self: *Waiter) void {
        self.wake();
        self.released = true;
        self.freeIfReleased();
    }

    fn freeIfReleased(self: *Waiter) void {
        if (self.released and self.pending == 0) {
            io_c.pp_mux_free(self.mux);
            self.pollers.deinit();
            self.* = .{ .mux = null };
        }
    }

    /// A null descriptor waits only for wake. Returns true for I/O readiness.
    /// Callers must hold the same protecting lock. A caller joining
    /// an outstanding wake waits for its original pollers to drain, then returns
    /// false so the owner can recheck descriptors replaced during that wake.
    pub fn wait(self: *Waiter, fd: ?io_c.pp_fd, writing: bool, lock: *core.Mutex) Waiter.Error!bool {
        return self.waitWith(fd, writing, lock, io_c.pp_mux_wait_once);
    }

    /// The poll function runs without the lock and follows pp_mux_wait_once's return convention.
    pub fn waitWith(self: *Waiter, fd: ?io_c.pp_fd, writing: bool, lock: *core.Mutex, comptime poll: @TypeOf(io_c.pp_mux_wait_once)) Waiter.Error!bool {
        self.pending += 1;
        defer {
            self.pending -= 1;
            self.freeIfReleased();
        }
        if (self.waking) {
            // A fresh, unsignalled poller may enter before this caller resumes.
            // Only wait for the wake to drain, not for all later I/O to finish.
            while (self.waking) self.pollers.drained.wait(lock);
            return false;
        }
        self.pollers.enter();
        defer {
            self.pollers.leaveLocked();
            // Retries cannot join this cohort and keep its wake signalled.
            if (self.pollers.in_flight == 0) {
                _ = io_c.pp_mux_reset_wake(self.mux);
                self.waking = false;
            }
        }
        lock.unlock();
        defer lock.lock();
        const result = poll(fd orelse io_c.pp_fd_invalid(), writing, io_c.pp_mux_wake_descriptor(self.mux));
        if (result < 0) return error.WaitFailed;
        return result > 0;
    }
};

pub const FileDescriptor = io_c.pp_fd;
pub const SocketDescriptor = io_c.pp_socket_fd;

/// A descriptor includes:
/// - The `fd` to watch for I/O events.
/// - The `io` interface to perform reads and writes.
pub const NativeDescriptor = struct {
    fd: FileDescriptor,
    io: NativeInterface,

    pub fn cleanup(self: NativeDescriptor) void {
        self.io.cleanup();
    }

    pub fn tunWrapper(self: NativeDescriptor) ?*TunWrapper {
        return switch (self.io) {
            .tun => |tun| tun,
            else => null,
        };
    }

    pub fn localAddress(self: NativeDescriptor) !SocketAddress {
        return switch (self.io) {
            .socket => |socket| socket.localAddress(),
            else => error.InvalidSocketMode,
        };
    }
};

pub const LinkDescriptor = NativeDescriptor;
pub const TunDescriptor = NativeDescriptor;

pub const DescriptorPair = union(Side) {
    link: LinkDescriptor,
    tun: TunDescriptor,

    pub fn unwrap(self: DescriptorPair) NativeDescriptor {
        return switch (self) {
            inline else => |value| value,
        };
    }
};

/// Native I/O for sockets and TUN devices.
/// Wrappers must remain at a stable address until cleanup, which destroys them.
/// Each wrapper must be cleaned up exactly once.
pub const NativeInterface = union(enum) {
    socket: *SocketWrapper,
    tun: *TunWrapper,

    pub fn isUnconnected(self: NativeInterface) bool {
        return switch (self) {
            .socket => |socket| socket.isUnconnected(),
            else => false,
        };
    }

    /// Packet I/O preserves optional endpoint metadata without exposing UDP
    /// socket details to the looper. Streams and TUN retain their byte I/O path.
    pub fn readPacket(self: NativeInterface, buf: []u8, address: *SocketAddress) Error!?usize {
        return switch (self) {
            .socket => |socket| if (socket.isUnconnected())
                try socket.receiveFrom(buf, address)
            else
                socket.read(buf),
            .tun => |tun| tun.read(buf),
        };
    }

    pub fn writePacket(self: NativeInterface, data: []const u8, offset: usize, address: ?SocketAddress) Error!usize {
        return switch (self) {
            .socket => |socket| if (socket.isUnconnected())
                socket.sendTo(data, address orelse return error.MissingDestination)
            else
                socket.write(data, offset),
            .tun => |tun| tun.write(data, offset),
        };
    }

    /// Resolve the wrapper's fd before releasing the caller's held I/O lock.
    /// The lock is reacquired before returning; no wrapper access occurs while waiting.
    pub fn waitForReadiness(self: NativeInterface, writing: bool, waiter: *Waiter, io_lock: *core.Mutex) Error!bool {
        const fd = switch (self) {
            inline else => |wrapper| wrapper.muxDescriptor() orelse return error.LibcFailure,
        };
        try self.setEventMask(!writing, writing);
        const ready = waiter.wait(fd, writing, io_lock) catch return error.LibcFailure;
        if (ready) try self.resetEvents();
        return ready;
    }

    pub fn setEventMask(self: NativeInterface, readable: bool, writable: bool) Error!void {
        if (self == .socket and !io_c.pp_socket_set_event_mask(self.socket.socket, readable, writable)) return error.LibcFailure;
    }

    pub fn resetEvents(self: NativeInterface) Error!void {
        if (self == .socket and !io_c.pp_socket_reset_events(self.socket.socket)) return error.LibcFailure;
    }

    pub fn read(self: NativeInterface, buf: []u8) Error!?usize {
        return switch (self) {
            inline else => |wrapper| wrapper.read(buf),
        };
    }

    pub fn write(self: NativeInterface, data: []const u8, offset: usize) Error!usize {
        return switch (self) {
            inline else => |wrapper| wrapper.write(data, offset),
        };
    }

    pub fn cleanup(self: NativeInterface) void {
        switch (self) {
            inline else => |wrapper| wrapper.cleanup(),
        }
    }

    pub fn lastErrorCode(self: NativeInterface) c_int {
        return switch (self) {
            inline else => |wrapper| wrapper.lastErrorCode(),
        };
    }
};

pub const SocketWrapper = struct {
    allocator: std.mem.Allocator,
    socket: io_c.pp_socket,
    remote_endpoint: ?SocketEndpoint = null,
    closes_on_empty_read: bool = false,
    is_closed: bool = false,

    /// Creates a connected socket (resolving hostnames in C), or one unconnected UDP socket for the requested families.
    /// A null endpoint selects unconnected UDP.
    /// Ownership transfers on successful looper attachment.
    pub fn create(
        allocator: std.mem.Allocator,
        endpoint: ?api.ExtendedEndpoint,
        options: SocketOptions,
    ) std.mem.Allocator.Error!?*SocketWrapper {
        if (endpoint == null and !options.ipv4 and !options.ipv6) return null;

        const socket_endpoint = endpoint orelse api.ExtendedEndpoint{
            .address = if (options.ipv6) "::" else "0.0.0.0",
            .proto = .init(.udp, options.port),
        };
        const socket = try open(allocator, socket_endpoint, endpoint == null, options) orelse return null;
        errdefer io_c.pp_socket_free(socket);
        const remote_endpoint: ?SocketEndpoint = if (endpoint) |value|
            SocketEndpoint.init(value) catch blk: {
                // Preserve the C resolver's selected peer without resolving again.
                var address: SocketAddress = undefined;
                if (!io_c.pp_socket_get_peer_address(socket, &address)) {
                    io_c.pp_socket_free(socket);
                    return null;
                }
                break :blk .{ .address = address, .type = value.proto.socket_type };
            }
        else
            null;
        const wrapper = try allocator.create(SocketWrapper);
        wrapper.* = .{
            .socket = socket,
            .remote_endpoint = remote_endpoint,
            .closes_on_empty_read = if (endpoint) |value| value.plainSocketType() == .tcp else false,
            .allocator = allocator,
        };
        return wrapper;
    }

    pub fn destroy(self: *SocketWrapper) void {
        log.write(.debug, "Destroy SocketWrapper");
        self.free();
        self.allocator.destroy(self);
    }

    fn open(
        allocator: std.mem.Allocator,
        endpoint: api.ExtendedEndpoint,
        unconnected: bool,
        options: SocketOptions,
    ) !?io_c.pp_socket {
        var c_address: util.TemporaryCString = .{};
        try c_address.init(allocator, endpoint.address);
        defer c_address.deinit();

        const reachability = options.reachability orelse reachabilityNone();
        log.writef(.debug, "SocketWrapper: Opening socket, protocol={s}, mode={s}, dual_stack={}", .{
            @tagName(endpoint.plainSocketType()),
            if (unconnected) "unconnected (bind)" else "connected (connect)",
            unconnected and options.ipv4 and options.ipv6,
        });
        const socket = io_c.pp_socket_open(
            c_address.ptr(),
            socketProto(endpoint),
            endpoint.proto.port,
            &.{
                .unconnected = unconnected,
                .dual_stack = unconnected and options.ipv4 and options.ipv6,
                .timeout_ms = options.timeout_ms,
                .reachability = &reachability,
                .configure = options.configure,
                .configure_ctx = options.configure_ctx,
            },
        ) orelse return null;

        _ = io_c.pp_socket_set_buffers(socket, options.buf_size, options.buf_size);
        return socket;
    }

    fn free(self: *SocketWrapper) void {
        if (self.is_closed) return;
        self.is_closed = true;
        io_c.pp_socket_free(self.socket);
    }

    fn nativeIO(self: *SocketWrapper) NativeInterface {
        return .{ .socket = self };
    }

    fn isUnconnected(self: *const SocketWrapper) bool {
        return self.remote_endpoint == null;
    }

    fn read(self: *const SocketWrapper, buf: []u8) !?usize {
        if (self.isUnconnected()) return error.InvalidSocketMode;
        const read_count = io_c.pp_socket_read(self.socket, buf.ptr, buf.len, null);
        return mapReadResult(.link, read_count, self.closes_on_empty_read);
    }

    fn write(self: *const SocketWrapper, data: []const u8, offset: usize) !usize {
        if (self.isUnconnected()) return error.InvalidSocketMode;
        if (offset > data.len) return error.InvalidOffset;
        const written = io_c.pp_socket_write(self.socket, data.ptr + offset, data.len - offset, null);
        return mapWriteResult(.link, written, false);
    }

    fn cleanup(self: *SocketWrapper) void {
        self.destroy();
    }

    fn lastErrorCode(_: SocketWrapper) c_int {
        return io_c.pp_socket_last_error_binding();
    }

    fn receiveFrom(self: *SocketWrapper, buf: []u8, address: *SocketAddress) !usize {
        if (!self.isUnconnected()) return error.InvalidSocketMode;
        const count = io_c.pp_socket_read(self.socket, buf.ptr, buf.len, address);
        if (count == io_c.PPIOErrorWouldBlock) return error.WouldBlock;
        if (count < 0) return datagramError(false);
        return @intCast(count);
    }

    fn sendTo(self: *const SocketWrapper, data: []const u8, address: SocketAddress) !usize {
        if (!self.isUnconnected()) return error.InvalidSocketMode;
        if (address.family != 4 and address.family != 6) return error.InvalidAddressFamily;
        return mapWriteResult(.link, io_c.pp_socket_write(self.socket, data.ptr, data.len, &address), false) catch |err| {
            return if (err == error.LibcFailure) datagramError(true) else err;
        };
    }

    fn datagramError(writing: bool) Error {
        // Truncation and per-destination errors (including asynchronous ICMP)
        // do not invalidate a shared UDP socket or its other peers.
        const code = io_c.pp_socket_last_error_binding();
        if (builtin.os.tag == .windows) {
            return switch (code) {
                io_c.WSAEMSGSIZE,
                io_c.WSAENETUNREACH,
                io_c.WSAEHOSTUNREACH,
                io_c.WSAECONNREFUSED,
                io_c.WSAECONNRESET, // ICMP port unreachable on unconnected UDP.
                io_c.WSAEAFNOSUPPORT,
                => error.DatagramDropped,
                io_c.WSAEINVAL => if (writing) error.DatagramDropped else error.LibcFailure,
                else => error.LibcFailure,
            };
        } else {
            return switch (code) {
                @backingInt(std.c.E.MSGSIZE),
                @backingInt(std.c.E.NETUNREACH),
                @backingInt(std.c.E.HOSTUNREACH),
                @backingInt(std.c.E.CONNREFUSED),
                @backingInt(std.c.E.AFNOSUPPORT),
                => error.DatagramDropped,
                // macOS reports a destination/socket family mismatch as EINVAL.
                @backingInt(std.c.E.INVAL) => if (writing) error.DatagramDropped else error.LibcFailure,
                else => error.LibcFailure,
            };
        }
    }

    fn localAddress(self: *const SocketWrapper) !SocketAddress {
        var address: SocketAddress = undefined;
        if (!io_c.pp_socket_get_address(self.socket, &address)) return error.LibcFailure;
        return address;
    }

    pub fn remoteAddress(self: *const SocketWrapper) ?SocketAddress {
        const endpoint = self.remote_endpoint orelse return null;
        return endpoint.address;
    }

    fn muxDescriptor(self: SocketWrapper) ?io_c.pp_fd {
        const fd = io_c.pp_socket_get_watch_fd(self.socket);
        return if (io_c.pp_fd_is_valid(fd)) fd else null;
    }

    pub fn linkDescriptor(self: *SocketWrapper) LinkDescriptor {
        return .{
            .fd = io_c.pp_socket_get_watch_fd(self.socket),
            .io = self.nativeIO(),
        };
    }
};

pub const TunWrapper = struct {
    allocator: std.mem.Allocator,
    tun: io_c.pp_tun,
    is_closed: bool = false,

    pub fn create(allocator: std.mem.Allocator, tun: io_c.pp_tun) std.mem.Allocator.Error!*TunWrapper {
        const self = try allocator.create(TunWrapper);
        self.* = .{ .tun = tun, .allocator = allocator };
        return self;
    }

    pub fn destroy(self: *TunWrapper) void {
        log.write(.debug, "Destroy TunWrapper");
        self.free();
        self.allocator.destroy(self);
    }

    fn free(self: *TunWrapper) void {
        if (self.is_closed) return;
        self.is_closed = true;
        io_c.pp_tun_free(self.tun);
    }

    fn nativeIO(self: *TunWrapper) NativeInterface {
        return .{ .tun = self };
    }

    fn read(self: *const TunWrapper, buf: []u8) !?usize {
        const read_count = io_c.pp_tun_read(self.tun, buf.ptr, buf.len);
        return mapReadResult(.tun, read_count, false);
    }

    fn write(self: *const TunWrapper, data: []const u8, offset: usize) !usize {
        if (offset > data.len) return error.InvalidOffset;
        const written = io_c.pp_tun_write(self.tun, data.ptr + offset, data.len - offset);
        return mapWriteResult(.tun, written, true);
    }

    fn cleanup(self: *TunWrapper) void {
        self.destroy();
    }

    fn lastErrorCode(_: TunWrapper) c_int {
        return io_c.pp_io_last_error_binding();
    }

    pub fn muxDescriptor(self: TunWrapper) ?io_c.pp_fd {
        const fd = io_c.pp_tun_get_watch_fd(self.tun);
        return if (io_c.pp_fd_is_valid(fd)) fd else null;
    }

    pub fn tunDescriptor(self: *TunWrapper) !TunDescriptor {
        const fd = self.muxDescriptor() orelse return error.LibcFailure;
        if (io_c.pp_fd_set_nonblocking(fd, null) != 0) return error.LibcFailure;
        return .{
            .fd = fd,
            .io = self.nativeIO(),
        };
    }
};

fn mapReadResult(_: Side, result: c_int, closes_on_empty_read: bool) !?usize {
    if (result == io_c.PPIOErrorWouldBlock) return error.WouldBlock;
    if (result < 0) return error.LibcFailure;
    if (result == 0) {
        if (closes_on_empty_read) return error.EndOfStream;
        return null;
    }
    return @intCast(result);
}

fn mapWriteResult(_: Side, result: c_int, comptime maps_no_space: bool) !usize {
    if (result == io_c.PPIOErrorWouldBlock) return error.WouldBlock;
    if (result == io_c.PPIOErrorNoBufs) return error.Backpressure;
    if (maps_no_space and result == io_c.PPIOErrorNoSpace) return error.Backpressure;
    if (result < 0) return error.LibcFailure;
    return @intCast(result);
}

/// A readiness-driven thread supplies borrowed input; writes submit directly.
/// No thread starts until a receiver is registered. Removal wakes and joins it.
pub const CallbackTransport = struct {
    pub const Descriptor = DescriptorPair;

    /// Packet callbacks borrow their payload and source until return. Clearing the
    /// receiver drains delivery before its context can be released.
    pub const OnReceive = ?*const fn (
        context: ?*anyopaque,
        bytes: []const u8,
        source: ?*const SocketAddress,
        code: i32,
    ) bool;

    pub const WriteResult = enum { ok, again, dropped, failed };

    allocator: std.mem.Allocator,
    descriptor: Descriptor,
    io_lock: core.Mutex = .{},
    readiness: Waiter,
    receive_thread: ?std.Thread = null,
    on_receive: OnReceive = null,
    receive_context: ?*anyopaque = null,
    stop_receiving: bool = false,
    writes_stopped: bool = false,

    /// Takes descriptor ownership on entry, including allocation failure.
    pub fn create(allocator: std.mem.Allocator, descriptor: Descriptor) std.mem.Allocator.Error!*CallbackTransport {
        errdefer releaseDescriptor(descriptor);
        const self = try allocator.create(CallbackTransport);
        errdefer allocator.destroy(self);
        self.* = .{
            .allocator = allocator,
            .descriptor = descriptor,
            .readiness = Waiter.init() orelse return error.OutOfMemory,
        };
        return self;
    }

    pub fn cleanup(self: *CallbackTransport) void {
        self.stopWrites();
        self.setOnReceive(null, null) catch unreachable;
        self.readiness.deinit();
        self.io_lock.deinit();
        releaseDescriptor(self.descriptor);
        self.allocator.destroy(self);
    }

    pub fn setOnReceive(self: *CallbackTransport, callback: OnReceive, context: ?*anyopaque) error{ReceiveSetupFailed}!void {
        if (callback == null) {
            self.io_lock.lock();
            self.stop_receiving = true;
            self.readiness.wake();
            self.io_lock.unlock();
            if (self.receive_thread) |thread| thread.join();
            self.receive_thread = null;
            self.on_receive = null;
            self.receive_context = null;
            return;
        }
        if (self.receive_thread != null) return error.ReceiveSetupFailed;
        self.on_receive = callback;
        self.receive_context = context;
        self.stop_receiving = false;
        self.receive_thread = std.Thread.spawn(.{}, receivePackets, .{self}) catch {
            self.on_receive = null;
            self.receive_context = null;
            return error.ReceiveSetupFailed;
        };
    }

    pub fn stopWrites(self: *CallbackTransport) void {
        self.io_lock.lock();
        self.writes_stopped = true;
        self.io_lock.unlock();
    }

    pub fn write(self: *CallbackTransport, bytes: []const u8, destination: ?SocketAddress) WriteResult {
        self.io_lock.lock();
        defer self.io_lock.unlock();
        if (self.writes_stopped) return .failed;
        const descriptor = self.descriptor.unwrap();
        const size = descriptor.io.writePacket(bytes, 0, destination) catch |err| return switch (err) {
            error.WouldBlock, error.Backpressure => .again,
            error.DatagramDropped => if (self.descriptor == .link) .dropped else .failed,
            else => .failed,
        };
        return if (size == bytes.len) .ok else .failed;
    }

    fn receivePackets(self: *CallbackTransport) void {
        const descriptor = self.descriptor.unwrap();
        var buffer: [65535]u8 = undefined;
        while (true) {
            self.io_lock.lock();
            if (self.stop_receiving) {
                self.io_lock.unlock();
                return;
            }
            var address = std.mem.zeroes(SocketAddress);
            const size = descriptor.io.readPacket(&buffer, &address) catch |err| {
                if (err == error.DatagramDropped) {
                    self.io_lock.unlock();
                    continue;
                }
                if (err == error.WouldBlock) {
                    _ = descriptor.io.waitForReadiness(false, &self.readiness, &self.io_lock) catch {
                        self.io_lock.unlock();
                        self.reportReceiveFailure();
                        return;
                    };
                    self.io_lock.unlock();
                    continue;
                }
                self.io_lock.unlock();
                self.reportReceiveFailure();
                return;
            } orelse {
                self.io_lock.unlock();
                self.reportReceiveFailure();
                return;
            };
            if (self.descriptor == .link and descriptor.io == .socket and !descriptor.io.isUnconnected())
                address = descriptor.io.socket.remoteAddress() orelse address;
            self.io_lock.unlock();
            if (!self.on_receive.?(self.receive_context, buffer[0..size], if (self.descriptor == .link) &address else null, 0)) return;
        }
    }

    fn reportReceiveFailure(self: *CallbackTransport) void {
        self.io_lock.lock();
        const stopping = self.stop_receiving;
        self.io_lock.unlock();
        if (!stopping) _ = self.on_receive.?(self.receive_context, &.{}, null, -1);
    }

    pub fn releaseDescriptor(descriptor: Descriptor) void {
        descriptor.unwrap().cleanup();
    }
};

pub const testing = struct {
    pub fn reachable(value: bool) ReachabilityInfo {
        var result = std.mem.zeroes(ReachabilityInfo);
        result.reachable = value;
        return result;
    }
    pub const mapReadResult = io_mod.mapReadResult;
    pub const mapWriteResult = io_mod.mapWriteResult;
    pub const datagramError = SocketWrapper.datagramError;
    pub const reachabilityNone = io_mod.reachabilityNone;
    pub const socketAddress = io_mod.socketAddress;
};
