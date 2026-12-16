// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const source = @import("source");
const ffi = source.ffi;
const io_c = ffi.io;
const Looper = source.net_looper.Looper;
const io = source.net_io;
const allocator = std.testing.allocator;

const test_helpers = @import("looper_test_helpers.zig");
const WakeMux = test_helpers.Mux;

const Mock = struct {
    fd: std.c.fd_t,
    loop: *Looper,
    reads: usize = 0,
    has_read: bool = false,
    cleanups: usize = 0,
    successful_writes: usize = 0,
    backpressure: bool = false,
    block: bool = false,
    writes: usize = 0,
    pub fn read(self: *Mock, data: []u8) c_int {
        if (self.has_read) return io_c.PPIOErrorWouldBlock;
        self.has_read = true;
        const n = std.c.read(self.fd, data.ptr, data.len);
        if (n < 0) return -1;
        return @intCast(n);
    }
    pub fn write(self: *Mock, data: []const u8) c_int {
        self.writes += 1;
        if (self.block) return io_c.PPIOErrorWouldBlock;
        if (self.backpressure) {
            self.backpressure = false;
            return io_c.PPIOErrorNoBufs;
        }
        self.successful_writes += 1;
        return @intCast(data.len);
    }
    pub fn cleanup(self: *Mock) void {
        self.cleanups += 1;
    }
    fn onRead(raw: ?*anyopaque, packets: io.Packets, _: ?[]const io.SocketAddress) anyerror!io.ReadAction {
        const self: *Mock = @ptrCast(@alignCast(raw.?));
        self.reads += 1;
        try std.testing.expectEqualStrings("x", packets[0]);
        try std.testing.expectError(error.ReentrantCall, self.loop.detach(.tun));
        try std.testing.expectError(error.ReentrantCall, self.loop.stop());
        return .pause;
    }
};

test "looper inline reads writes retries and synchronous detach" {
    const wake = try WakeMux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    var fds: [2]std.c.fd_t = undefined;
    try std.testing.expectEqual(0, std.c.pipe(&fds));
    defer _ = std.c.close(fds[0]);
    defer _ = std.c.close(fds[1]);
    var mock = Mock{ .fd = fds[0], .loop = loop };

    const args = Looper.AttachArguments{
        .pair = .{ .tun = try test_helpers.pipeDescriptor(&mock) },
        .on_read = .{ .context = &mock, .callback = Mock.onRead },
    };
    try loop.attach(args);
    try std.testing.expect(loop.isAttached(.tun));
    try std.testing.expect(!loop.isAttached(.link));
    try std.testing.expectError(error.SideAlreadyAttached, loop.attach(args));
    try std.testing.expectEqual(1, std.c.write(fds[1], "x", 1));
    try std.testing.expectEqual(0, mock.reads);
    wake.signal();
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try wake.reset();
    try std.testing.expectEqual(1, mock.reads);
    try loop.resumeReading(.tun);
    mock.backpressure = true;
    const packets: io.Packets = &.{"abc"};
    try loop.write(packets, .tun, null);
    try std.testing.expectEqual(0, mock.successful_writes);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(0, mock.successful_writes);
    try std.testing.expect(try test_helpers.poll(loop, null));
    try std.testing.expectEqual(1, mock.successful_writes);
    const writes_before_queue = mock.writes;
    try loop.write(packets, .tun, null);
    try std.testing.expectEqual(writes_before_queue, mock.writes);
    try std.testing.expectEqual(1, mock.successful_writes);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(2, mock.successful_writes);
    mock.block = true;
    try loop.write(packets, .tun, null);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    const writes = mock.writes;
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(writes, mock.writes);
    try loop.detach(.tun);
    try std.testing.expectEqual(2, mock.successful_writes);
    try std.testing.expectEqual(1, mock.cleanups);
    try std.testing.expect(!loop.isAttached(.tun));
    try loop.stop();
}

test "write backpressure preserves an explicitly paused opposite side" {
    const wake = try WakeMux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    var fds: [2]std.c.fd_t = undefined;
    try std.testing.expectEqual(0, std.c.pipe(&fds));
    defer _ = std.c.close(fds[0]);
    defer _ = std.c.close(fds[1]);
    var link = Mock{ .fd = fds[0], .loop = loop };
    var tun = Mock{ .fd = fds[1], .loop = loop, .backpressure = true };
    // Keep borrowed callback contexts alive through destruction.
    defer loop.destroy();

    try loop.attach(.{
        .pair = .{ .link = try test_helpers.pipeDescriptor(&link) },
        .on_read = .{ .context = &link, .callback = Mock.onRead },
    });
    try loop.attach(.{
        .pair = .{ .tun = try test_helpers.pipeDescriptor(&tun) },
    });
    try std.testing.expectEqual(1, std.c.write(fds[1], "x", 1));
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(1, link.reads);
    link.has_read = false;
    try std.testing.expectEqual(1, std.c.write(fds[1], "x", 1));
    try loop.write(&.{"out"}, .tun, null);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expect(try test_helpers.poll(loop, null));
    try std.testing.expectEqual(1, tun.successful_writes);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(1, link.reads);
    try loop.resumeReading(.link);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(2, link.reads);
    try loop.stop();
    try std.testing.expectEqual(1, link.cleanups);
    try std.testing.expectEqual(1, tun.cleanups);
}

test "caller mux wake interrupts an idle loop and survives looper destruction" {
    const Producer = struct {
        extern "c" fn usleep(c_uint) c_int;
        fn signal(wake: WakeMux) void {
            _ = usleep(20_000);
            wake.signal();
        }
    };
    var timer = io.Timer{};
    var timed_out = false;
    const wake = try WakeMux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    var destroyed = false;
    defer if (!destroyed) loop.destroy();
    // A watchdog makes a missing wake fail without hanging the test suite.
    try loop.scheduleTimer(&timer, 2000, .{ .context = &timed_out, .callback = struct {
        fn timeout(raw: ?*anyopaque) void {
            const expired: *bool = @ptrCast(raw.?);
            expired.* = true;
        }
    }.timeout });
    const producer = try std.Thread.spawn(.{}, Producer.signal, .{wake});
    const continued = try test_helpers.poll(loop, null);
    producer.join();
    try std.testing.expect(continued);
    try std.testing.expect(!timed_out);
    loop.cancelTimer(&timer);

    var fd = [_]std.c.pollfd{.{ .fd = io_c.pp_mux_wake_descriptor(wake.handle), .events = std.c.POLL.IN, .revents = 0 }};
    // The shared mux consumes its wake while returning control to the owner.
    try std.testing.expectEqual(0, std.c.poll(&fd, 1, 0));
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try wake.reset();
    try std.testing.expectEqual(0, std.c.poll(&fd, 1, 0));
    try loop.stop();
    loop.destroy();
    destroyed = true;
    wake.signal();
    try wake.reset();
}
