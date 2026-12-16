// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");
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
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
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
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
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
    if (comptime builtin.os.tag == .windows) return error.SkipZigTest;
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

const TimerProbe = struct {
    calls: usize = 0,
    caller_thread: std.Thread.Id,
    ran_on_caller: bool = false,

    fn run(raw: ?*anyopaque) void {
        const self: *TimerProbe = @ptrCast(@alignCast(raw.?));
        self.ran_on_caller = self.caller_thread == std.Thread.getCurrentId();
        self.calls += 1;
    }
};

test "looper runs and cancels timers on its caller" {
    try std.testing.expectError(error.MuxFailure, Looper.create(std.testing.allocator, .{ .mux = null }));
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    const looper = try Looper.create(std.testing.allocator, .{
        .mux = mux,
    });
    defer looper.destroy();
    var timer = io.Timer{};
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    const task: io.TimedTask = .{ .context = &probe, .callback = TimerProbe.run };
    try looper.scheduleTimer(&timer, 1, task);
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
    // Exercise a wake unrelated to the timer, even on an otherwise idle mux.
    try std.testing.expect(source.ffi.io.pp_mux_wake(mux));
    try test_helpers.expectTimerCount(looper, &probe.calls, 1);
    try std.testing.expect(probe.ran_on_caller);

    try looper.scheduleTimer(&timer, 0, task);
    looper.cancelTimer(&timer);
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try looper.scheduleTimer(&timer, 1000, task);
    try looper.scheduleTimer(&timer, 0, task);
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);

    try looper.scheduleTimer(&timer, 0, task);
    try looper.stop();
    try looper.stop();
    try std.testing.expect(!try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);
    try std.testing.expectError(error.LooperUnavailable, looper.scheduleTimer(&timer, 0, task));
}

test "timer callback can cancel a due task and rearm for the next iteration" {
    const Probe = struct {
        looper: *Looper,
        first: io.Timer = .{},
        other: io.Timer = .{},
        calls: usize = 0,
        other_calls: usize = 0,

        fn run(context: ?*anyopaque) void {
            const self: *@This() = @ptrCast(@alignCast(context.?));
            self.calls += 1;
            self.looper.cancelTimer(&self.other);
            if (self.calls == 1) {
                self.looper.scheduleTimer(&self.first, 0, .{ .context = self, .callback = run }) catch unreachable;
            }
        }

        fn otherRun(context: ?*anyopaque) void {
            const self: *@This() = @ptrCast(@alignCast(context.?));
            self.other_calls += 1;
        }
    };
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    const looper = try Looper.create(std.testing.allocator, .{ .mux = mux });
    defer looper.destroy();
    var probe = Probe{ .looper = looper };
    try looper.scheduleTimer(&probe.first, 0, .{ .context = &probe, .callback = Probe.run });
    try looper.scheduleTimer(&probe.other, 0, .{ .context = &probe, .callback = Probe.otherRun });
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expectEqual(@as(usize, 0), probe.other_calls);
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);
}

test "looper waits for the earlier timer deadline" {
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    const looper = try Looper.create(std.testing.allocator, .{ .mux = mux });
    defer looper.destroy();
    var later = io.Timer{};
    var earlier = io.Timer{};
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    const task: io.TimedTask = .{ .context = &probe, .callback = TimerProbe.run };
    try looper.scheduleTimer(&later, 5000, task);
    const start = source.core.monotonicNs();
    try looper.scheduleTimer(&earlier, 10, task);
    try test_helpers.expectTimerCount(looper, &probe.calls, 1);
    const elapsed = source.core.monotonicNs() - start;
    // A generous bound distinguishes the timer deadline from the poll timeout.
    try std.testing.expect(elapsed >= 10 * std.time.ns_per_ms);
    try std.testing.expect(elapsed < std.time.ns_per_s);
    try std.testing.expect(probe.ran_on_caller);
    looper.cancelTimer(&later);
}

test "looper shares the daemon wake event without spinning or losing a wake" {
    const c = source.ffi.io;
    const mux = c.pp_mux_create(1) orelse return error.MuxCreationFailed;
    defer c.pp_mux_free(mux);
    const looper = try Looper.create(std.testing.allocator, .{ .mux = mux });
    defer looper.destroy();

    // Commands already queued before entering the wait must remain observable.
    try std.testing.expect(c.pp_mux_wake(mux));
    try std.testing.expect(try test_helpers.poll(looper, null));

    const Probe = struct {
        loop: *Looper,
        entered: std.atomic.Value(bool) = .init(false),
        done: std.atomic.Value(bool) = .init(false),
        alive: bool = false,
        failure: ?io.Failure = null,

        fn run(self: *@This()) void {
            self.entered.store(true, .release);
            self.alive = self.loop.loopOnce(null, &self.failure);
            self.done.store(true, .release);
        }
    };
    var probe = Probe{ .loop = looper };
    const worker = try std.Thread.spawn(.{}, Probe.run, .{&probe});
    defer {
        _ = c.pp_mux_wake(mux);
        worker.join();
    }
    for (0..5000) |_| {
        if (probe.entered.load(.acquire)) break;
        source.core.sleepMs(1);
    }
    try std.testing.expect(probe.entered.load(.acquire));
    source.core.sleepMs(20);
    try std.testing.expect(!probe.done.load(.acquire));
    try std.testing.expect(c.pp_mux_wake(mux));
    for (0..5000) |_| {
        if (probe.done.load(.acquire)) break;
        source.core.sleepMs(1);
    }
    try std.testing.expect(probe.done.load(.acquire));
    try std.testing.expect(probe.alive);
    try std.testing.expect(probe.failure == null);
}

test "timer replacement failure preserves the old task and token" {
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    const looper = try Looper.create(failing.allocator(), .{ .mux = mux });
    defer looper.destroy();
    var timer = io.Timer{};
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    try looper.scheduleTimer(&timer, 0, .{ .context = &probe, .callback = TimerProbe.run });
    const old_id = timer.id;
    failing.fail_index = failing.alloc_index;
    try std.testing.expectError(error.OutOfMemory, looper.scheduleTimer(&timer, 1000, .{
        .context = &probe,
        .callback = TimerProbe.run,
    }));
    try std.testing.expectEqual(old_id, timer.id);
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expect(probe.ran_on_caller);
}

test "timer expiry cannot invoke a context after cancellation or stop" {
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    const looper = try Looper.create(std.testing.allocator, .{ .mux = mux });
    defer looper.destroy();
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    // The scheduler stores the token value, not this temporary's address.
    var copied: io.Timer = timer: {
        var temporary = io.Timer{};
        try looper.scheduleTimer(&temporary, 1, .{ .context = &probe, .callback = TimerProbe.run });
        break :timer temporary;
    };
    source.core.sleepMs(20);
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
    looper.cancelTimer(&copied);
    try std.testing.expect(try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
    try looper.scheduleTimer(&copied, 0, .{ .context = &probe, .callback = TimerProbe.run });
    try looper.stop();
    try std.testing.expect(!try test_helpers.poll(looper, 0));
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
}

const RearmingTimer = struct {
    looper: *Looper = undefined,
    tasks: usize = 0,
    timer: io.Timer = .{},
    fn task(raw: ?*anyopaque) void {
        const self: *RearmingTimer = @ptrCast(@alignCast(raw.?));
        self.tasks += 1;
        // A zero-delay replacement must wait for another caller-driven iteration.
        self.looper.scheduleTimer(&self.timer, 0, .{ .context = self, .callback = task }) catch unreachable;
    }
};

test "looper lifecycle and timers are caller driven" {
    var probe = RearmingTimer{};
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    probe.looper = loop;
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try loop.scheduleTimer(&probe.timer, 1000, .{ .context = &probe, .callback = RearmingTimer.task });
    try loop.scheduleTimer(&probe.timer, 0, .{ .context = &probe, .callback = RearmingTimer.task });
    try std.testing.expectEqual(0, probe.tasks);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(1, probe.tasks);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(2, probe.tasks);
    loop.cancelTimer(&probe.timer);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(2, probe.tasks);
    try loop.scheduleTimer(&probe.timer, 2, .{ .context = &probe, .callback = RearmingTimer.task });
    try std.testing.expect(try test_helpers.poll(loop, null));
    try std.testing.expectEqual(3, probe.tasks);
    try loop.stop();
    try loop.stop();
    try std.testing.expect(!try test_helpers.poll(loop, 0));
    try std.testing.expectError(error.LooperUnavailable, loop.scheduleTimer(&probe.timer, 0, .{ .callback = RearmingTimer.task }));
}

test "timer callbacks can cancel and replace other ready tasks" {
    const Tasks = struct {
        loop: *Looper,
        cancel: io.Timer = .{},
        replace: io.Timer = .{},
        calls: usize = 0,
        fn edit(raw: ?*anyopaque) void {
            const self: *@This() = @ptrCast(@alignCast(raw.?));
            self.loop.cancelTimer(&self.cancel);
            self.loop.scheduleTimer(&self.replace, 0, .{ .context = self, .callback = called }) catch unreachable;
        }
        fn called(raw: ?*anyopaque) void {
            const self: *@This() = @ptrCast(@alignCast(raw.?));
            self.calls += 1;
        }
    };
    const wake = try test_helpers.Mux.init();
    defer wake.deinit();
    const loop = try Looper.create(allocator, .{
        .mux = wake.handle,
    });
    defer loop.destroy();
    var tasks = Tasks{ .loop = loop };
    var first = io.Timer{};
    try loop.scheduleTimer(&first, 0, .{ .context = &tasks, .callback = Tasks.edit });
    try loop.scheduleTimer(&tasks.cancel, 0, .{ .context = &tasks, .callback = Tasks.called });
    try loop.scheduleTimer(&tasks.replace, 0, .{ .context = &tasks, .callback = Tasks.called });
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(0, tasks.calls);
    try std.testing.expect(try test_helpers.poll(loop, 0));
    try std.testing.expectEqual(1, tasks.calls);
    // Tokens for already executed tasks remain harmless.
    loop.cancelTimer(&first);
    loop.cancelTimer(&tasks.replace);
}

test "looper borrows its mux across allocation failure and replacement" {
    const mux = try test_helpers.Mux.init();
    defer mux.deinit();
    var probe = RearmingTimer{};
    const options = Looper.Options{
        .mux = mux.handle,
    };
    try std.testing.expectError(error.MuxFailure, Looper.create(allocator, .{
        .mux = null,
    }));
    var failing = std.testing.FailingAllocator.init(allocator, .{ .fail_index = 0 });
    try std.testing.expectError(error.OutOfMemory, Looper.create(failing.allocator(), options));
    for (0..2) |_| {
        const loop = try Looper.create(allocator, options);
        {
            defer loop.destroy();
            probe.looper = loop;
            try loop.scheduleTimer(&probe.timer, 0, .{ .context = &probe, .callback = RearmingTimer.task });
            try std.testing.expect(try test_helpers.poll(loop, 0));
        }
        mux.signal();
        try std.testing.expect(source.ffi.io.pp_mux_wait(mux.handle, 0, null) > 0);
    }
    try std.testing.expectEqual(@as(usize, 2), probe.tasks);
}
