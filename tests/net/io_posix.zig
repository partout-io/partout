// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const builtin = @import("builtin");
const core = source.core;
const net = source.net;

const source = @import("source");
const ffi = source.ffi;
const test_helpers = @import("looper_test_helpers.zig");
const Looper = source.net_looper.Looper;
const api = source.core.api;
const io = source.net_io;
const io_c = ffi.io;

const Waiter = io.Waiter;
const mapReadResult = io.testing.mapReadResult;
const mapWriteResult = io.testing.mapWriteResult;
const reachabilityNone = io.testing.reachabilityNone;

test "constructs empty reachability" {
    const reachability = reachabilityNone();
    try std.testing.expect(!reachability.reachable);
}

test "resolved endpoints become socket addresses with host-order ports and IPv6 scopes" {
    const v4 = try io.testing.socketAddress(.{ .address = "192.0.2.1", .proto = .init(.udp, 1194) });
    try std.testing.expectEqual(@as(u8, 4), v4.family);
    try std.testing.expectEqualSlices(u8, &.{ 192, 0, 2, 1 }, v4.address[0..4]);
    try std.testing.expectEqual(@as(u16, 1194), v4.port);
    const v6 = try io.testing.socketAddress(.{ .address = "fe80::1%12", .proto = .init(.udp, 51820) });
    try std.testing.expectEqual(@as(u8, 6), v6.family);
    try std.testing.expectEqualSlices(u8, &.{ 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, &v6.address);
    try std.testing.expectEqual(@as(u32, 12), v6.scope_id);
    try std.testing.expectEqual(@as(u16, 51820), v6.port);
    const unscoped = try io.testing.socketAddress(.{ .address = "::1", .proto = .init(.tcp, 443) });
    try std.testing.expectEqual(@as(u32, 0), unscoped.scope_id);
    for ([_][]const u8{ "vpn.example.com", "fe80::1%bad", "fe80::1%", "127.0.0.1%0" }) |invalid| {
        try std.testing.expectError(error.InvalidEndpoint, io.testing.socketAddress(.{ .address = invalid, .proto = .init(.udp, 1194) }));
    }
}

test "SocketEndpoint preserves transport and formats owned-by-caller IP text" {
    const cases = [_]struct { text: []const u8, transport: api.IPSocketType, family: api.Address.Family }{
        .{ .text = "192.0.2.1", .transport = .udp, .family = .v4 },
        .{ .text = "192.0.2.1", .transport = .udp4, .family = .v4 },
        .{ .text = "192.0.2.1", .transport = .tcp, .family = .v4 },
        .{ .text = "192.0.2.1", .transport = .tcp4, .family = .v4 },
        .{ .text = "2001:db8::1", .transport = .tcp6, .family = .v6 },
        .{ .text = "fe80::1%12", .transport = .udp6, .family = .v6 },
    };
    for (cases) |case| {
        const endpoint = try io.SocketEndpoint.init(.{ .address = case.text, .proto = .init(case.transport, 1194) });
        try std.testing.expectEqual(case.transport, endpoint.type);
        try std.testing.expectEqual(if (case.transport == .tcp or case.transport == .tcp4 or case.transport == .tcp6) io.SocketType.tcp else .udp, endpoint.plainSocketType());
        var buffer: [64]u8 = undefined;
        const address = try endpoint.ipAddress(&buffer);
        try std.testing.expectEqualStrings(case.text, address.raw);
        try std.testing.expectEqual(case.family, address.family);
        try std.testing.expect(!address.owned);
        const roundtrip = try io.SocketEndpoint.init(.{ .address = address.raw, .proto = .init(case.transport, endpoint.address.port) });
        try std.testing.expectEqualDeep(endpoint, roundtrip);
        var tiny: [1]u8 = undefined;
        try std.testing.expectError(error.NoSpaceLeft, endpoint.ipAddress(&tiny));
    }
    try std.testing.expectError(error.InvalidEndpoint, io.SocketEndpoint.init(.{ .address = "vpn.example.com", .proto = .init(.udp, 1194) }));
}

test "maps native socket read results" {
    try std.testing.expectError(error.WouldBlock, mapReadResult(.link, io_c.PPIOErrorWouldBlock, false));
    try std.testing.expectEqual(@as(?usize, null), try mapReadResult(.link, 0, false));
    try std.testing.expectError(error.EndOfStream, mapReadResult(.link, 0, true));
    try std.testing.expectEqual(@as(?usize, 42), try mapReadResult(.link, 42, true));
}

test "maps native write backpressure results" {
    try std.testing.expectError(error.WouldBlock, mapWriteResult(.link, io_c.PPIOErrorWouldBlock, false));
    try std.testing.expectError(error.Backpressure, mapWriteResult(.link, io_c.PPIOErrorNoBufs, false));
    try std.testing.expectError(error.LibcFailure, mapWriteResult(.link, io_c.PPIOErrorNoSpace, false));
    try std.testing.expectError(error.Backpressure, mapWriteResult(.tun, io_c.PPIOErrorNoSpace, true));
    try std.testing.expectEqual(@as(usize, 7), try mapWriteResult(.link, 7, false));
}

test "socket wrapper rejects an invalid remote address" {
    try std.testing.expect((try io.SocketWrapper.create(std.testing.allocator, .{ .address = " \t", .proto = api.EndpointProtocol.init(.udp, 1194) }, .{
        .timeout_ms = 0,
        .buf_size = 0,
    })) == null);
}

test "native interface dispatches to owned sockets and tunnels" {
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
    std.testing.refAllDecls(io.NativeInterface);
    const allocator = std.testing.allocator;
    const socket = try allocator.create(io.SocketWrapper);
    socket.* = .{
        .allocator = allocator,
        .socket = null,
        .remote_endpoint = try io.SocketEndpoint.init(.{ .address = "127.0.0.1", .proto = .init(.udp, 1194) }),
        .closes_on_empty_read = false,
    };
    const native_socket = socket.linkDescriptor().io;
    defer native_socket.cleanup();
    const tun = try source.mock.createTun(allocator);
    defer tun.destroy();
    const descriptor = try tun.tunDescriptor();
    try std.testing.expect(io_c.pp_fd_is_valid(descriptor.fd));
    try std.testing.expect(descriptor.tunWrapper() == tun);
    const native_tun = descriptor.io;
    try std.testing.expect(native_tun.tun == tun);
    try std.testing.expect(native_socket.socket == socket);
    try std.testing.expect(native_socket == .socket);
    try std.testing.expect(native_tun == .tun);
    // Invalid offsets are rejected before reaching the native handles.
    for ([_]io.NativeInterface{ native_socket, native_tun }) |native| {
        try std.testing.expectError(error.InvalidOffset, native.write("", 1));
    }
}

test "TUN wrapper rejects a missing watch descriptor" {
    const tun = try io.TunWrapper.create(std.testing.allocator, null);
    defer tun.destroy();
    try std.testing.expectError(error.LibcFailure, tun.tunDescriptor());
}

test "TUN looper descriptor is made nonblocking by the wrapper" {
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
    const libc = struct {
        extern "c" fn close(c_int) c_int;
    };
    var fds: [2]std.c.fd_t = undefined;
    if (std.c.pipe(&fds) != 0) return error.PipeFailed;
    defer _ = libc.close(fds[0]);
    defer _ = libc.close(fds[1]);
    const before: std.c.O = @bitCast(@as(u32, @intCast(std.c.fcntl(fds[0], std.c.F.GETFL))));
    try std.testing.expect(!before.NONBLOCK);
    const tun = try io.TunWrapper.create(std.testing.allocator, null);
    defer tun.destroy();
    tun.tun = io_c.pp_tun_wrap_fd(fds[0], false) orelse return error.OutOfMemory;
    const descriptor = try tun.tunDescriptor();
    var waiter = net.Waiter.init() orelse return error.TestUnexpectedResult;
    defer waiter.deinit();
    var mutex: core.Mutex = .{};
    defer mutex.deinit();
    mutex.lock();
    defer mutex.unlock();
    try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "!", 1));
    try std.testing.expect(try descriptor.io.waitForReadiness(false, &waiter, &mutex));
    try std.testing.expectEqual(fds[0], descriptor.fd);
    try std.testing.expect(descriptor.io.tun == tun);
    const after: std.c.O = @bitCast(@as(u32, @intCast(std.c.fcntl(fds[0], std.c.F.GETFL))));
    try std.testing.expect(after.NONBLOCK);
}

test "socket argument errors are rejected before native I/O" {
    const endpoint = try io.SocketEndpoint.init(.{ .address = "127.0.0.1", .proto = .init(.udp, 1194) });
    var socket = io.SocketWrapper{
        .allocator = std.testing.allocator,
        .socket = null,
        .remote_endpoint = endpoint,
    };
    const native = io.NativeInterface{ .socket = &socket };
    var buf: [8]u8 = undefined;

    try std.testing.expect(!native.isUnconnected());
    try std.testing.expectError(error.InvalidOffset, native.writePacket("payload", 8, null));
    try std.testing.expectError(error.InvalidOffset, native.write("payload", 8));

    socket.remote_endpoint = null;
    try std.testing.expectError(error.InvalidSocketMode, native.read(&buf));
    try std.testing.expectError(error.InvalidSocketMode, native.write("payload", 0));
    try std.testing.expectError(error.MissingDestination, native.writePacket("payload", 0, null));
    for ([_]u8{ 0, 5, 255 }) |family| {
        var invalid_address = endpoint.address;
        invalid_address.family = family;
        try std.testing.expectError(error.InvalidAddressFamily, native.writePacket("payload", 0, invalid_address));
    }

    // Valid arguments reach the invalid native handle and retain its native error.
    try std.testing.expectError(error.LibcFailure, native.writePacket("payload", 0, endpoint.address));
    const invalid_handle: c_int = if (builtin.os.tag == .windows) io_c.WSAENOTSOCK else @backingInt(std.c.E.BADF);
    try std.testing.expectEqual(invalid_handle, native.lastErrorCode());
}

test "looper owns heap TUN wrapper and closes transferred handle exactly once" {
    var probe = source.mock.TunStats{};
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(std.testing.allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    {
        const descriptor = try probe.descriptor(std.testing.allocator);
        try loop.attach(.{ .pair = .{ .tun = descriptor } });
        try std.testing.expectEqual(@as(usize, 0), probe.cleanups);
    }
    try loop.detach(.tun);
    try std.testing.expectEqual(@as(usize, 1), probe.cleanups);
    try loop.stop();
    try std.testing.expectEqual(@as(usize, 1), probe.cleanups);
}

test "POSIX readiness wait releases the ownership lock while waiting for UDP" {
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
    const local = (try io.SocketWrapper.create(std.testing.allocator, null, .{ .ipv4 = true, .ipv6 = false })) orelse return error.TestUnexpectedResult;
    defer local.destroy();
    const peer = (try io.SocketWrapper.create(std.testing.allocator, null, .{ .ipv4 = true, .ipv6 = false })) orelse return error.TestUnexpectedResult;
    defer peer.destroy();
    var destination = try local.linkDescriptor().localAddress();
    destination.address[0..4].* = .{ 127, 0, 0, 1 };
    const native = local.linkDescriptor().io;
    var waiter = net.Waiter.init() orelse return error.TestUnexpectedResult;
    defer waiter.deinit();
    var mutex: core.Mutex = .{};
    defer mutex.deinit();
    {
        mutex.lock();
        defer mutex.unlock();
        try std.testing.expect(try native.waitForReadiness(true, &waiter, &mutex));
    }
    const Sender = struct {
        fn send(lock: *core.Mutex, socket: *io.SocketWrapper, address: io.SocketAddress) void {
            lock.lock();
            defer lock.unlock();
            _ = socket.linkDescriptor().io.writePacket("udp", 0, address) catch unreachable;
        }
    };
    mutex.lock();
    const thread = try std.Thread.spawn(.{}, Sender.send, .{ &mutex, peer, destination });
    const ready = native.waitForReadiness(false, &waiter, &mutex);
    mutex.unlock();
    thread.join();
    try std.testing.expect(try ready);
    var packet: [16]u8 = undefined;
    var address: io.SocketAddress = undefined;
    try std.testing.expectEqual(@as(usize, 3), try native.readPacket(&packet, &address));
    try std.testing.expectEqualStrings("udp", packet[0..3]);
}

test "callback TUN copies callbacks and owns context only after successful wrapping" {
    const Probe = struct {
        closes: usize = 0,
        writes: usize = 0,
        fn read(_: ?*anyopaque, dst: [*c]u8, len: usize) callconv(.c) c_int {
            if (len < 3) return io_c.PartoutIOWouldBlock;
            @memcpy(dst[0..3], "tun");
            return 3;
        }
        fn write(raw: ?*anyopaque, _: [*c]const u8, len: usize) callconv(.c) c_int {
            const self: *@This() = @ptrCast(@alignCast(raw orelse unreachable));
            self.writes += 1;
            return if (len == 3) 3 else io_c.PartoutIONoBufs;
        }
        fn close(raw: ?*anyopaque) callconv(.c) void {
            const self: *@This() = @ptrCast(@alignCast(raw orelse unreachable));
            self.closes += 1;
        }
        fn watch(_: ?*anyopaque) callconv(.c) isize {
            return 123;
        }
    };
    var probe = Probe{};
    var callbacks = io_c.partout_tun_callbacks{
        .read = Probe.read,
        .write = Probe.write,
        .close = Probe.close,
        .watch = null,
    };
    try std.testing.expect(io_c.pp_tun_wrap_callbacks(&probe, &callbacks) == null);
    try std.testing.expectEqual(@as(usize, 0), probe.closes);
    callbacks.watch = Probe.watch;
    const tun = io_c.pp_tun_wrap_callbacks(&probe, &callbacks) orelse return error.OutOfMemory;
    {
        defer io_c.pp_tun_free(tun);
        callbacks = .{ .read = null, .write = null, .close = null, .watch = null };
        var bytes: [3]u8 = undefined;
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_tun_read(tun, &bytes, bytes.len));
        try std.testing.expectEqualStrings("tun", &bytes);
        try std.testing.expectEqual(io_c.PPIOErrorWouldBlock, io_c.pp_tun_read(tun, &bytes, 1));
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_tun_write(tun, &bytes, bytes.len));
        try std.testing.expectEqual(io_c.PPIOErrorNoBufs, io_c.pp_tun_write(tun, &bytes, 1));
        const watch = io_c.pp_tun_get_watch_fd(tun);
        if (builtin.os.tag == .windows) {
            try std.testing.expectEqual(@as(usize, 123), @intFromPtr(watch));
        } else {
            try std.testing.expectEqual(@as(c_int, 123), watch);
        }
    }
    try std.testing.expectEqual(@as(usize, 1), probe.closes);
    try std.testing.expectEqual(@as(usize, 2), probe.writes);
}

test "POSIX TUN preserves packet framing and borrowed descriptors" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Native = struct {
        extern "c" fn partout_tun_wrap_fd(fd: c_int, owned: bool) io_c.pp_tun;
        extern "c" fn close(fd: c_int) c_int;
    };
    var fds: [2]c_int = undefined;
    if (std.c.pipe(&fds) != 0) return error.PipeFailed;
    defer _ = Native.close(fds[0]);
    defer _ = Native.close(fds[1]);
    const reader = Native.partout_tun_wrap_fd(fds[0], false) orelse return error.OutOfMemory;
    const writer = Native.partout_tun_wrap_fd(fds[1], false) orelse {
        io_c.pp_tun_free(reader);
        return error.OutOfMemory;
    };
    {
        defer io_c.pp_tun_free(reader);
        defer io_c.pp_tun_free(writer);
        for ([_]u8{ 0x45, 0x60 }) |version| {
            const packet = [_]u8{ version, 1, 2, 3 };
            try std.testing.expectEqual(@as(c_int, 4), io_c.pp_tun_write(writer, &packet, packet.len));
            var wire: [8]u8 = undefined;
            const header_len: usize = if (builtin.os.tag.isDarwin()) 4 else 0;
            const wire_len = header_len + packet.len;
            try std.testing.expectEqual(@as(isize, @intCast(wire_len)), std.c.read(fds[0], &wire, wire_len));
            if (builtin.os.tag.isDarwin()) {
                const family: u32 = if (version == 0x45) std.c.AF.INET else std.c.AF.INET6;
                try std.testing.expectEqual(family, std.mem.readInt(u32, wire[0..4], .big));
            }
            try std.testing.expectEqualSlices(u8, &packet, wire[header_len..wire_len]);
            try std.testing.expectEqual(@as(isize, @intCast(wire_len)), std.c.write(fds[1], &wire, wire_len));
            var received: [4]u8 = undefined;
            try std.testing.expectEqual(@as(c_int, 4), io_c.pp_tun_read(reader, &received, received.len));
            try std.testing.expectEqualSlices(u8, &packet, &received);
        }
    }
    try std.testing.expect(std.c.fcntl(fds[0], std.c.F.GETFD) != -1);
    try std.testing.expect(std.c.fcntl(fds[1], std.c.F.GETFD) != -1);
}

fn failWait(_: io_c.pp_fd, _: bool, _: io_c.pp_fd) callconv(.c) c_int {
    return -1;
}

test "waiter returns a named failure and completes cleanup" {
    var waiter = Waiter.init() orelse return error.MuxCreationFailed;
    defer waiter.deinit();
    var lock: core.Mutex = .{};
    defer lock.deinit();
    lock.lock();
    defer lock.unlock();

    try std.testing.expectError(error.WaitFailed, waiter.waitWith(null, false, &lock, failWait));
    try std.testing.expectEqual(@as(usize, 0), waiter.pending);
}

test "waiter initializes its mux before waiting" {
    var waiter = Waiter.init() orelse return error.MuxCreationFailed;
    defer waiter.deinit();
    var lock: core.Mutex = .{};
    defer lock.deinit();
    lock.lock();
    defer lock.unlock();

    try std.testing.expect(waiter.mux != null);
    try std.testing.expect(io_c.pp_mux_wake(waiter.mux));
    try std.testing.expect(!try waiter.wait(null, false, &lock));
    try std.testing.expectEqual(@as(usize, 0), waiter.pending);
}

const WakeRegression = struct {
    var hold_original = std.atomic.Value(bool).init(true);
    var original_returned = std.atomic.Value(bool).init(false);
    var native_calls = std.atomic.Value(usize).init(0);

    fn waitOnce(fd: io_c.pp_fd, writing: bool, wake_fd: io_c.pp_fd) callconv(.c) c_int {
        _ = native_calls.fetchAdd(1, .seq_cst);
        const result = io_c.pp_mux_wait_once(fd, writing, wake_fd);
        if (writing) {
            original_returned.store(true, .seq_cst);
            while (hold_original.load(.seq_cst)) core.sleepMs(1);
        }
        return result;
    }

    const Request = struct {
        waiter: *Waiter,
        lock: *core.Mutex,
        writing: bool = false,
        retry: bool = false,
        result: ?bool = null,
        failed: bool = false,

        fn run(self: *Request) void {
            self.lock.lock();
            defer self.lock.unlock();
            self.result = self.waiter.waitWith(null, self.writing, self.lock, waitOnce) catch {
                self.failed = true;
                return;
            };
            if (self.retry) self.result = self.waiter.waitWith(null, false, self.lock, waitOnce) catch {
                self.failed = true;
                return;
            };
        }
    };

    fn awaitPending(waiter: *Waiter, lock: *core.Mutex, pending: usize, polling: usize) !void {
        for (0..3000) |_| {
            lock.lock();
            const ready = waiter.pending == pending and waiter.pollers.in_flight == polling;
            lock.unlock();
            if (ready) return;
            core.sleepMs(1);
        }
        return error.TestUnexpectedResult;
    }
};

test "waiter retries cannot retain a shared wake while original pollers drain" {
    for ([_]bool{ false, true }) |release| {
        WakeRegression.hold_original.store(true, .seq_cst);
        WakeRegression.original_returned.store(false, .seq_cst);
        WakeRegression.native_calls.store(0, .seq_cst);
        var waiter = Waiter.init() orelse return error.MuxCreationFailed;
        defer if (waiter.mux != null) waiter.deinit();
        var lock: core.Mutex = .{};
        defer lock.deinit();
        var retrying = WakeRegression.Request{ .waiter = &waiter, .lock = &lock, .retry = true };
        var original = WakeRegression.Request{ .waiter = &waiter, .lock = &lock, .writing = true };
        const first = try std.Thread.spawn(.{}, WakeRegression.Request.run, .{&retrying});
        var first_joined = false;
        errdefer if (!first_joined) {
            WakeRegression.hold_original.store(false, .seq_cst);
            lock.lock();
            waiter.wake();
            lock.unlock();
            first.join();
        };
        const second = try std.Thread.spawn(.{}, WakeRegression.Request.run, .{&original});
        var second_joined = false;
        errdefer if (!second_joined) {
            WakeRegression.hold_original.store(false, .seq_cst);
            lock.lock();
            waiter.wake();
            lock.unlock();
            second.join();
        };
        try WakeRegression.awaitPending(&waiter, &lock, 2, 2);
        lock.lock();
        waiter.wake();
        waiter.wake(); // Duplicate wake must not extend the cohort.
        lock.unlock();
        try WakeRegression.awaitPending(&waiter, &lock, 2, 1);
        for (0..3000) |_| {
            if (WakeRegression.original_returned.load(.seq_cst)) break;
            core.sleepMs(1);
        }
        try std.testing.expect(WakeRegression.original_returned.load(.seq_cst));
        try std.testing.expectEqual(@as(usize, 2), WakeRegression.native_calls.load(.seq_cst));
        if (release) {
            lock.lock();
            waiter.deinit();
            lock.unlock();
        }
        WakeRegression.hold_original.store(false, .seq_cst);
        first.join();
        first_joined = true;
        second.join();
        second_joined = true;
        try std.testing.expect(!retrying.failed and !original.failed);
        try std.testing.expectEqual(false, retrying.result.?);
        try std.testing.expectEqual(false, original.result.?);
        try std.testing.expectEqual(@as(usize, 0), waiter.pending);
        try std.testing.expect(!waiter.waking);

        if (release) {
            try std.testing.expect(waiter.mux == null);
            continue;
        }

        // A subsequent generation must really block, rather than observe stale wake.
        var fresh = WakeRegression.Request{ .waiter = &waiter, .lock = &lock };
        const third = try std.Thread.spawn(.{}, WakeRegression.Request.run, .{&fresh});
        defer {
            lock.lock();
            waiter.wake();
            lock.unlock();
            third.join();
        }
        try WakeRegression.awaitPending(&waiter, &lock, 1, 1);
    }
}
