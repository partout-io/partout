// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");
const source = @import("source");
const test_helpers = @import("looper_test_helpers.zig");
const io = source.net_io;
const Looper = source.net_looper.Looper;
const allocator = std.testing.allocator;
const Atomic = std.atomic.Value(usize);
const libc = struct {
    extern "c" fn close(std.c.fd_t) c_int;
};

const ReadProbe = struct {
    loop: *Looper,
    calls: Atomic = .init(0),
    total: Atomic = .init(0),
    first_count: usize = 0,
    last: [64]u8 = undefined,
    last_size: usize = 0,
    first_pointer: ?[*]const u8 = null,
    reused_storage: bool = true,
    caller_thread: std.Thread.Id,
    on_caller: bool = true,
    lifecycle_rejected: bool = false,
    pause: bool = false,
    fail_callback: bool = false,
    failure: ?io.Failure = null,
    failures: usize = 0,

    fn read(raw: ?*anyopaque, packets: io.Packets, addresses: ?[]const io.SocketAddress) anyerror!io.ReadAction {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        self.on_caller = self.on_caller and self.caller_thread == std.Thread.getCurrentId();
        try std.testing.expect(addresses == null);
        if (self.first_pointer) |pointer| {
            self.reused_storage = self.reused_storage and pointer == packets[0].ptr;
        } else self.first_pointer = packets[0].ptr;
        if (self.calls.load(.acquire) == 0) self.first_count = packets.len;
        for (packets) |packet| {
            @memcpy(self.last[0..packet.len], packet);
            self.last_size = packet.len;
        }
        self.loop.detach(.tun) catch |err| {
            self.lifecycle_rejected = err == error.ReentrantCall;
        };
        _ = self.total.fetchAdd(packets.len, .release);
        _ = self.calls.fetchAdd(1, .release);
        if (self.fail_callback) return error.ReadCallbackFailed;
        return if (self.pause) .pause else .keep;
    }

    fn failed(raw: ?*anyopaque, failure: io.Failure) void {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        self.failures += 1;
        self.failure = failure;
    }

    fn attach(self: *@This(), pair: io.DescriptorPair) Looper.AttachArguments {
        return .{
            .pair = pair,
            .on_read = .{ .context = self, .callback = read },
            .on_failure = .{ .context = self, .callback = failed },
        };
    }
};

const Mock = struct {
    fd: std.c.fd_t,
    output: [128]u8 = undefined,
    output_len: usize = 0,
    block_writes: bool = false,
    backpressure_once: bool = false,
    fail_read: bool = false,
    fail_read_after: ?usize = null,
    reads: usize = 0,
    read_capacity: usize = 0,
    partial_once: bool = false,
    nested_write: ?*Looper = null,
    fail_after: ?usize = null,
    writes: usize = 0,
    cleaned: usize = 0,

    pub fn read(self: *Mock, data: []u8) c_int {
        if (self.fail_read) return -1;
        if (self.fail_read_after) |count| if (self.reads >= count) return -1;
        var byte: [1]u8 = undefined;
        if (std.c.read(self.fd, &byte, 1) != 1) return source.ffi.io.PPIOErrorWouldBlock;
        self.reads += 1;
        self.read_capacity = data.len;
        data[0] = byte[0];
        return 1;
    }
    pub fn write(self: *Mock, data: []const u8) c_int {
        if (self.nested_write) |loop| {
            self.nested_write = null;
            loop.write(&.{"C"}, .tun, null) catch return -1;
        }
        if (self.block_writes) return source.ffi.io.PPIOErrorWouldBlock;
        if (self.fail_after) |limit| if (self.writes >= limit) return -1;
        if (self.backpressure_once) {
            self.backpressure_once = false;
            return source.ffi.io.PPIOErrorNoBufs;
        }
        if (self.partial_once) {
            self.partial_once = false;
            self.output[self.output_len] = data[0];
            self.output_len += 1;
            return 1;
        }
        self.writes += 1;
        @memcpy(self.output[self.output_len..][0..data.len], data);
        self.output_len += data.len;
        return @intCast(data.len);
    }
    pub fn cleanup(self: *Mock) void {
        self.cleaned += 1;
    }

    fn pair(self: *Mock) !io.DescriptorPair {
        return .{ .tun = try test_helpers.pipeDescriptor(self) };
    }
};

fn pipe() ![2]std.c.fd_t {
    var fds: [2]std.c.fd_t = undefined;
    if (std.c.pipe(&fds) != 0) return error.PipeFailed;
    errdefer {
        _ = libc.close(fds[0]);
        _ = libc.close(fds[1]);
    }
    const flags = std.c.fcntl(fds[0], std.c.F.GETFL, @as(c_int, 0));
    if (std.c.fcntl(fds[0], std.c.F.SETFL, flags | @as(c_int, @bitCast(std.c.O{ .NONBLOCK = true }))) < 0) return error.FcntlFailed;
    return fds;
}

fn closePipe(fds: [2]std.c.fd_t) void {
    _ = libc.close(fds[0]);
    _ = libc.close(fds[1]);
}

test "owned reads bound batches and drain remaining packets" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    for ([_]io.Side{ .link, .tun }) |side| {
        for ([_]usize{ 256 * 1024, 8 }) |max_read_size| {
            for ([_]usize{ 128, 7 }) |max_read_count| {
                const fds = try pipe();
                defer closePipe(fds);
                const wake = try test_helpers.Mux.init();
                defer wake.deinit();
                var mock = Mock{ .fd = fds[0] };
                const loop = try Looper.create(allocator, .{
                    .mux = wake.handle,

                    .max_read_size = max_read_size,
                    .max_read_count = max_read_count,
                });
                defer loop.destroy();
                var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
                const descriptor = (try mock.pair()).tun;
                try loop.attach(probe.attach(switch (side) {
                    .link => .{ .link = descriptor },
                    .tun => .{ .tun = descriptor },
                }));
                const payload = @as([128]u8, @splat('x'));
                try std.testing.expectEqual(@as(isize, payload.len), std.c.write(fds[1], &payload, payload.len));
                try std.testing.expectEqual(@as(usize, 0), mock.reads);
                try test_helpers.wait(loop, &probe.total, payload.len);
                try std.testing.expectEqual(@min(@as(usize, 16), max_read_count, max_read_size), probe.first_count);
                try std.testing.expectEqual(@as(usize, 64 * 1024), mock.read_capacity);
                try std.testing.expect(probe.on_caller and probe.reused_storage and probe.lifecycle_rejected);
                try loop.stop();
                try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
            }
        }
    }
}

test "reads reuse owned storage without allocating between iterations" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var failing = std.testing.FailingAllocator.init(allocator, .{});
    const loop = try Looper.create(failing.allocator(), .{
        .mux = wake.handle,

        .tun_buf_size = 16,
    });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[0] };
    var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
    try loop.attach(probe.attach(try mock.pair()));
    failing.fail_index = failing.alloc_index;
    try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "x", 1));
    try test_helpers.wait(loop, &probe.calls, 1);
    try std.testing.expectEqualStrings("x", probe.last[0..probe.last_size]);
    try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "y", 1));
    try test_helpers.wait(loop, &probe.calls, 2);
    try std.testing.expectEqualStrings("y", probe.last[0..probe.last_size]);
    try std.testing.expectEqual(@as(usize, 16), mock.read_capacity);
    try std.testing.expect(probe.reused_storage and probe.on_caller);
    try loop.stop();
}

test "copies write payloads and descriptors across partial writes and backpressure" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[1], .partial_once = true, .backpressure_once = true };
    try loop.attach(.{ .pair = try mock.pair() });
    var payload = "copied".*;
    var packets = [_]io.Packet{ &payload, "-", "second" };
    try loop.write(&packets, .tun, null);
    @memset(&payload, 'x');
    packets = .{ "changed", "changed", "changed" };
    try std.testing.expectEqual(@as(usize, 0), mock.writes);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(@as(usize, 0), mock.writes);
    for (0..10) |_| {
        if (mock.writes == 3) break;
        try std.testing.expect(try test_helpers.poll(loop, 100));
    }
    try std.testing.expectEqual(@as(usize, 3), mock.writes);
    try std.testing.expectEqualStrings("copied-second", mock.output[0..mock.output_len]);
    try loop.stop();
}

test "idle TUN writes the entire batch without polling or allocating" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var failing = std.testing.FailingAllocator.init(allocator, .{});
    var tun = source.mock.MockTun{};
    const loop = try Looper.create(failing.allocator(), .{ .mux = wake.handle });
    defer loop.destroy();
    try loop.attach(.{ .pair = .{ .tun = try tun.descriptor() } });
    failing.fail_index = failing.alloc_index;
    try loop.write(&.{ "first", "second" }, .tun, null);
    try std.testing.expectEqual(2, tun.writes);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(2, tun.writes);
}

test "TUN backpressure queues only the remaining packets and preserves later submissions" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var tun = source.mock.MockTun{ .block_after = 1 };
    const loop = try Looper.create(allocator, .{ .mux = wake.handle });
    defer loop.destroy();
    try loop.attach(.{ .pair = .{ .tun = try tun.descriptor() } });
    try loop.write(&.{ "first", "second", "third" }, .tun, null);
    try std.testing.expectEqual(1, tun.writes);
    tun.block_after = null;
    try loop.write(&.{"fourth"}, .tun, null);
    try std.testing.expectEqual(1, tun.writes);
    for (0..10) |_| {
        if (tun.writes == 4) break;
        try std.testing.expect(try test_helpers.poll(loop, 100));
    }
    try std.testing.expectEqual(4, tun.writes);
}

test "TUN short write queues the batch until a later drain" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var tun = source.mock.MockTun{ .short_write = true };
    const loop = try Looper.create(allocator, .{ .mux = wake.handle });
    defer loop.destroy();
    try loop.attach(.{ .pair = .{ .tun = try tun.descriptor() } });
    try loop.write(&.{ "first", "second" }, .tun, null);
    tun.short_write = false;
    try std.testing.expectEqual(null, try loop.flushWrites(.tun));
    try std.testing.expectEqual(2, tun.writes);
}

test "native TUN rejects an empty packet before invoking the write callback" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{ .mux = wake.handle });
    defer loop.destroy();
    var tun = source.mock.MockTun{};
    try loop.attach(.{ .pair = .{ .tun = try tun.descriptor() } });
    try loop.write(&.{ "first", "", "later" }, .tun, null);
    const failure = (try loop.flushWrites(.tun)) orelse return error.TestUnexpectedResult;
    try std.testing.expectEqual(error.LibcFailure, failure.io.cause);
    try std.testing.expectEqual(@as(usize, 1), tun.writes);
}

test "shutdown flush attempts writes without dispatching callbacks or waiting" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Mode = enum { writable, blocked, failed };
    for ([_]Mode{ .writable, .blocked, .failed }) |mode| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{
            .mux = wake.handle,
        });
        defer loop.destroy();
        var mock = Mock{ .fd = fds[0], .block_writes = mode == .blocked, .fail_after = if (mode == .failed) 0 else null };
        var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
        try loop.attach(probe.attach(try mock.pair()));
        try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "x", 1));
        var timer: io.Timer = .{};
        var fired = false;
        try loop.scheduleTimer(&timer, 0, .{ .context = &fired, .callback = struct {
            fn call(raw: ?*anyopaque) void {
                const value: *bool = @ptrCast(@alignCast(raw.?));
                value.* = true;
            }
        }.call });
        try loop.write(&.{"exit"}, .tun, null);
        const failure = try loop.flushWrites(.tun);
        try std.testing.expectEqual(mode == .failed, failure != null);
        try std.testing.expectEqual(@as(usize, if (mode == .writable) 1 else 0), mock.writes);
        if (mode == .writable) try std.testing.expectEqualStrings("exit", mock.output[0..mock.output_len]);
        try std.testing.expect(!fired);
        try std.testing.expectEqual(@as(usize, 0), mock.reads);
        try std.testing.expectEqual(@as(usize, 0), probe.failures);
        try loop.detach(.tun);
        try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
    }
}

test "detach stop and destroy free pending write copies" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Action = enum { detach, stop, deinit };
    inline for (.{ Action.detach, Action.stop, Action.deinit }) |action| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{
            .mux = wake.handle,
        });
        var destroyed = false;
        defer if (!destroyed) loop.destroy();
        var mock = Mock{ .fd = fds[0], .block_writes = true };
        try loop.attach(.{ .pair = try mock.pair() });
        try loop.write(&.{ "pending", "also pending" }, .tun, null);
        try std.testing.expect(try test_helpers.poll(loop, 0));
        switch (action) {
            .detach => try loop.detach(.tun),
            .stop => try loop.stop(),
            .deinit => {
                loop.destroy();
                destroyed = true;
            },
        }
        try std.testing.expectEqual(@as(usize, 0), mock.writes);
        try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
    }
}

test "read and callback failures report the cause and detach the side" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Failure = enum { io, partial, callback };
    for (std.enums.values(Failure)) |failure| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{
            .mux = wake.handle,
        });
        defer loop.destroy();
        var mock = Mock{ .fd = fds[0], .fail_read = failure == .io, .fail_read_after = if (failure == .partial) 1 else null };
        var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId(), .fail_callback = failure == .callback };
        try loop.attach(probe.attach(try mock.pair()));
        try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "x", 1));
        var reported_failure: ?io.Failure = null;
        try std.testing.expect(loop.loopOnce(10, &reported_failure));
        try std.testing.expect(reported_failure != null);
        try std.testing.expect(!loop.isAttached(.tun));
        try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
        try std.testing.expectEqual(@as(usize, 1), probe.failures);
        try std.testing.expectEqual(@as(usize, if (failure == .io) 0 else 1), probe.total.load(.acquire));
        switch (failure) {
            .io, .partial => try std.testing.expectEqual(error.LibcFailure, probe.failure.?.io.cause),
            .callback => try std.testing.expectEqual(error.ReadCallbackFailed, probe.failure.?.user),
        }
    }
}

test "a direct write in the read callback preserves the native error from a partial read batch" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Probe = struct {
        fd: std.c.fd_t,
        loop: *Looper,
        read_one: bool = false,
        attempted_write: bool = false,

        pub fn read(self: *@This(), out: []u8) c_int {
            if (self.read_one) {
                std.c._errno().* = @backingInt(std.c.E.IO);
                return -1;
            }
            self.read_one = true;
            return @intCast(std.c.read(self.fd, out.ptr, 1));
        }

        pub fn write(self: *@This(), _: []const u8) c_int {
            self.attempted_write = true;
            std.c._errno().* = @backingInt(std.c.E.AGAIN);
            return source.ffi.io.PPIOErrorWouldBlock;
        }

        pub fn cleanup(_: *@This()) void {}

        fn echo(raw: ?*anyopaque, packets: io.Packets, _: ?[]const io.SocketAddress) anyerror!io.ReadAction {
            const self: *@This() = @ptrCast(@alignCast(raw.?));
            try self.loop.write(packets, .tun, null);
            return .keep;
        }
    };

    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{ .mux = wake.handle });
    defer loop.destroy();
    var probe = Probe{ .fd = fds[0], .loop = loop };
    var observer = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
    try loop.attach(.{
        .pair = .{ .tun = try test_helpers.pipeDescriptor(&probe) },
        .on_read = .{ .context = &probe, .callback = Probe.echo },
        .on_failure = .{ .context = &observer, .callback = ReadProbe.failed },
    });
    try std.testing.expectEqual(1, std.c.write(fds[1], "x", 1));
    var reported: ?io.Failure = null;
    try std.testing.expect(loop.loopOnce(10, &reported));
    try std.testing.expect(probe.attempted_write);
    try std.testing.expectEqual(error.LibcFailure, reported.?.io.cause);
    const expected: c_int = @backingInt(std.c.E.IO);
    try std.testing.expectEqual(expected, reported.?.io.code);
    try std.testing.expectEqual(expected, observer.failure.?.io.code);
}

test "validates attachment sizes and write destinations before taking ownership" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{ .mux = wake.handle, .tun_buf_size = 0 });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[0] };
    const pair = try mock.pair();
    defer pair.tun.cleanup();
    try std.testing.expectError(error.InvalidBuffers, loop.attach(.{ .pair = pair }));
    try std.testing.expectEqual(@as(usize, 0), mock.cleaned);
    try std.testing.expectError(error.SideNotAttached, loop.write(&.{"x"}, .tun, null));
    try loop.write(&.{}, .tun, null);
    try loop.stop();
    try std.testing.expectError(error.LooperUnavailable, loop.write(&.{"x"}, .tun, null));
}

test "initialization and owned read attachment roll back allocation failures" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Scenario = struct {
        fn run(test_allocator: std.mem.Allocator) !void {
            const fds = try pipe();
            defer closePipe(fds);
            const wake = try test_helpers.Mux.init();
            defer wake.deinit();
            const loop = try Looper.create(test_allocator, .{
                .mux = wake.handle,
            });
            defer loop.destroy();
            var mock = Mock{ .fd = fds[0] };
            const pair = try mock.pair();
            loop.attach(.{ .pair = pair }) catch |err| {
                defer pair.tun.cleanup();
                try std.testing.expect(!loop.isAttached(.tun));
                try std.testing.expectEqual(@as(usize, 0), mock.cleaned);
                return err;
            };
            try loop.stop();
            try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
        }
    };
    try std.testing.checkAllAllocationFailures(allocator, Scenario.run, .{});
}

test "failed copied batches preserve already queued writes" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var failing = std.testing.FailingAllocator.init(allocator, .{});
    const loop = try Looper.create(failing.allocator(), .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[1], .block_writes = true };
    try loop.attach(.{ .pair = try mock.pair() });
    try loop.write(&.{"head"}, .tun, null);
    mock.block_writes = false;
    failing.fail_index = failing.alloc_index;
    const burst: [32][]const u8 = @splat("packet");
    try std.testing.expectError(error.OutOfMemory, loop.write(&burst, .tun, null));
    failing.fail_index = std.math.maxInt(usize);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(@as(usize, 1), mock.writes);
    try std.testing.expectEqualStrings("head", mock.output[0..mock.output_len]);
    try loop.stop();
}

test "read callbacks pause until resumed" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{ .mux = wake.handle, .max_read_count = 1 });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[0] };
    var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId(), .pause = true };
    try loop.attach(probe.attach(try mock.pair()));
    try std.testing.expectEqual(@as(isize, 2), std.c.write(fds[1], "xy", 2));
    try test_helpers.wait(loop, &probe.calls, 1);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(@as(usize, 1), mock.reads);
    try loop.resumeReading(.tun);
    try test_helpers.wait(loop, &probe.calls, 2);
    try std.testing.expectEqualStrings("y", probe.last[0..probe.last_size]);
    try loop.stop();
}

test "write failure reports the cause and discards later queued copies" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const fds = try pipe();
    defer closePipe(fds);
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    var mock = Mock{ .fd = fds[1], .fail_after = 1 };
    var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
    try loop.attach(probe.attach(try mock.pair()));
    try loop.write(&.{ "one", "two", "later" }, .tun, null);
    var reported_failure: ?io.Failure = null;
    try std.testing.expect(loop.loopOnce(0, &reported_failure));
    try std.testing.expect(reported_failure != null);
    try std.testing.expectEqualStrings("one", mock.output[0..mock.output_len]);
    try std.testing.expectEqual(error.LibcFailure, probe.failure.?.io.cause);
    try std.testing.expectEqual(@as(usize, 1), probe.failures);
    try std.testing.expect(!loop.isAttached(.tun));
    try std.testing.expectEqual(@as(usize, 1), mock.cleaned);
}

test "owned reads honor packet and byte limits across iterations" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    for ([_]bool{ false, true }) |limit_bytes| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{
            .mux = wake.handle,

            .max_read_count = if (limit_bytes) 2 else 1,
            .max_read_size = if (limit_bytes) 1 else 1024,
        });
        defer loop.destroy();
        var mock = Mock{ .fd = fds[0] };
        var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
        try loop.attach(probe.attach(try mock.pair()));
        try std.testing.expectEqual(@as(isize, 2), std.c.write(fds[1], "xy", 2));
        try std.testing.expect(try test_helpers.poll(loop, 0));
        try std.testing.expectEqual(@as(usize, 1), probe.total.load(.acquire));
        try std.testing.expect(try test_helpers.poll(loop, 0));
        try std.testing.expectEqual(@as(usize, 2), probe.total.load(.acquire));
        try std.testing.expectEqual(@as(usize, 2), probe.calls.load(.acquire));
        try loop.stop();
    }
}

test "reads without an observer drain data and still report failures" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    for ([_]bool{ false, true }) |fail_read| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{
            .mux = wake.handle,
        });
        defer loop.destroy();
        var mock = Mock{ .fd = fds[0], .fail_read = fail_read };
        var probe = ReadProbe{ .loop = loop, .caller_thread = std.Thread.getCurrentId() };
        try loop.attach(.{ .pair = try mock.pair(), .on_failure = .{ .context = &probe, .callback = ReadProbe.failed } });
        try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "x", 1));
        var reported_failure: ?io.Failure = null;
        try std.testing.expect(loop.loopOnce(10, &reported_failure));
        try std.testing.expectEqual(fail_read, reported_failure != null);
        if (fail_read) {
            try std.testing.expectEqual(error.LibcFailure, probe.failure.?.io.cause);
            try std.testing.expect(!loop.isAttached(.tun));
        } else {
            try std.testing.expectEqual(@as(usize, 1), mock.reads);
            try std.testing.expectEqual(@as(isize, 1), std.c.write(fds[1], "y", 1));
            try std.testing.expect(try test_helpers.poll(loop, 10));
            try std.testing.expectEqual(@as(usize, 2), mock.reads);
        }
        try std.testing.expectEqual(@as(usize, 0), probe.calls.load(.acquire));
        try loop.stop();
    }
}

test "UDP packet errors discard only the bad packet and retain the link" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    const socket = (try io.SocketWrapper.create(allocator, null, .{})) orelse return error.SocketFailed;
    const peer = (try io.SocketWrapper.create(allocator, null, .{ .ipv6 = false })) orelse return error.SocketFailed;
    defer peer.destroy();
    var remote = try peer.linkDescriptor().localAddress();
    remote.address[0..4].* = .{ 127, 0, 0, 1 };
    try loop.attach(.{ .pair = .{ .link = socket.linkDescriptor() } });
    try std.testing.expectError(error.MissingDestination, loop.write(&.{"x"}, .link, null));
    const oversized = @as([65535]u8, @splat(0));
    try loop.write(&.{ &oversized, "valid" }, .link, remote);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expect(loop.isAttached(.link));
    var bytes: [64]u8 = undefined;
    var sender: io.SocketAddress = undefined;
    const size = for (0..500) |_| {
        break (peer.linkDescriptor().io.readPacket(&bytes, &sender) catch |err| {
            if (err != error.WouldBlock) return err;
            try std.testing.expect(try test_helpers.poll(loop, 10));
            continue;
        }) orelse return error.EndOfStream;
    } else return error.Timeout;
    try std.testing.expectEqualStrings("valid", bytes[0..size]);
    try std.testing.expect(loop.isAttached(.link));
    try loop.stop();
}

fn attachTcp(loop: *Looper) !std.Io.net.Stream {
    const address: std.Io.net.IpAddress = .{ .ip4 = .loopback(0) };
    var server = try address.listen(std.testing.io, .{});
    defer server.deinit(std.testing.io);
    const socket = (try io.SocketWrapper.create(allocator, .{
        .address = "127.0.0.1",
        .proto = .init(.tcp, server.socket.address.getPort()),
    }, .{ .timeout_ms = 1000, .buf_size = 4096 })) orelse return error.SocketFailed;
    loop.attach(.{ .pair = .{ .link = socket.linkDescriptor() } }) catch |err| {
        socket.destroy();
        return err;
    };
    return server.accept(std.testing.io);
}

test "idle TCP writes the entire batch without polling or allocating" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var failing = std.testing.FailingAllocator.init(allocator, .{});
    const loop = try Looper.create(failing.allocator(), .{ .mux = wake.handle });
    defer loop.destroy();
    const peer = try attachTcp(loop);
    defer peer.close(std.testing.io);

    failing.fail_index = failing.alloc_index;
    try loop.write(&.{ "first", "second" }, .link, null);
    try loop.detach(.link);
    var reader = peer.reader(std.testing.io, &.{});
    var bytes: [11]u8 = undefined;
    try reader.interface.readSliceAll(&bytes);
    try std.testing.expectEqualStrings("firstsecond", &bytes);
}

test "TCP resumes a blocked batch in order from owned bytes" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var counting = std.testing.FailingAllocator.init(allocator, .{});
    const loop = try Looper.create(counting.allocator(), .{ .mux = wake.handle });
    defer loop.destroy();
    const peer = try attachTcp(loop);
    defer peer.close(std.testing.io);

    // Exceed the small send buffer before the peer starts reading.
    const payload = try allocator.alloc(u8, 1024 * 1024);
    defer allocator.free(payload);
    for (payload, 0..) |*byte, i| byte.* = @intCast(i % 251);
    const before = counting.alloc_index;
    try loop.write(&.{ payload, "tail" }, .link, null);
    try std.testing.expect(counting.alloc_index > before);
    @memset(payload, 0);
    try loop.write(&.{"later"}, .link, null);

    const received = try allocator.alloc(u8, payload.len + "taillater".len);
    defer allocator.free(received);
    var offset: usize = 0;
    for (0..1000) |_| {
        const n = std.c.recv(peer.socket.handle, received[offset..].ptr, received.len - offset, std.c.MSG.DONTWAIT);
        if (n == 0) return error.EndOfStream;
        if (n < 0) {
            if (std.c.errno(n) != .AGAIN) return error.ReceiveFailed;
        } else {
            offset += @intCast(n);
            if (offset == received.len) break;
        }
        try std.testing.expect(try test_helpers.poll(loop, 5));
    } else return error.Timeout;
    for (received[0..payload.len], 0..) |byte, i| try std.testing.expectEqual(@as(u8, @intCast(i % 251)), byte);
    try std.testing.expectEqualStrings("taillater", received[payload.len..]);
}

test "nested TUN writes follow the entire direct batch even after a short write or backpressure" {
    if (builtin.os.tag == .windows) return error.SkipZigTest;
    const Mode = enum { full, partial, blocked, backpressure };
    for (std.enums.values(Mode)) |mode| {
        const fds = try pipe();
        defer closePipe(fds);
        const wake = try test_helpers.Mux.init();
        defer wake.deinit();
        const loop = try Looper.create(allocator, .{ .mux = wake.handle });
        defer loop.destroy();
        var mock = Mock{
            .fd = fds[1],
            .nested_write = loop,
            .partial_once = mode == .partial,
            .block_writes = mode == .blocked,
            .backpressure_once = mode == .backpressure,
        };
        try loop.attach(.{ .pair = try mock.pair() });
        try loop.write(&.{ "A1", "B" }, .tun, null);
        mock.block_writes = false;
        try loop.write(&.{"D"}, .tun, null);
        try std.testing.expectEqual(null, try loop.flushWrites(.tun));
        try std.testing.expectEqualStrings("A1BCD", mock.output[0..mock.output_len]);
    }
}

test "TCP allocation failure after a partial send prevents later writes and fails the link" {
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    var failing = std.testing.FailingAllocator.init(allocator, .{});
    const loop = try Looper.create(failing.allocator(), .{ .mux = wake.handle });
    defer loop.destroy();
    const peer = try attachTcp(loop);
    defer peer.close(std.testing.io);

    const payload = try allocator.alloc(u8, 1024 * 1024);
    defer allocator.free(payload);
    @memset(payload, 'X');
    failing.fail_index = failing.alloc_index;
    try std.testing.expectError(error.OutOfMemory, loop.write(&.{payload}, .link, null));
    failing.fail_index = std.math.maxInt(usize);
    try loop.write(&.{"later"}, .link, null);
    const failure = (try loop.flushWrites(.link)) orelse return error.MissingWriteFailure;
    try std.testing.expectEqual(error.OutOfMemory, failure.io.cause);
    var reported: ?io.Failure = null;
    try std.testing.expect(loop.loopOnce(0, &reported));
    try std.testing.expectEqual(error.OutOfMemory, reported.?.io.cause);
    try std.testing.expectEqual(io.Side.link, reported.?.io.side);
    try std.testing.expect(!loop.isAttached(.link));

    var reader = peer.reader(std.testing.io, &.{});
    const count = try reader.interface.readSliceShort(payload);
    try std.testing.expect(count > 0 and count < payload.len);
    try std.testing.expect(std.mem.allEqual(u8, payload[0..count], 'X'));
}
