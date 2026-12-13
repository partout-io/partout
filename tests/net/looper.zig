// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");

const source = @import("source");
const test_helpers = @import("looper_test_helpers.zig");

const io = source.net_io;
const Looper = source.net_looper.Looper;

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
    try std.testing.expectError(error.MuxFailure, Looper.init(std.testing.allocator, .{ .mux = null }));
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{
        .mux = mux,
    });
    defer looper.deinit();
    var timer = io.Timer{};
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    const task: io.TimedTask = .{ .context = &probe, .callback = TimerProbe.run };
    try looper.scheduleTimer(&timer, 1, task);
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
    try std.testing.expect(try test_helpers.poll(&looper, 100));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expect(probe.ran_on_caller);

    try looper.scheduleTimer(&timer, 0, task);
    looper.cancelTimer(&timer);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try looper.scheduleTimer(&timer, 1000, task);
    try looper.scheduleTimer(&timer, 0, task);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);

    try looper.scheduleTimer(&timer, 0, task);
    try looper.stop();
    try looper.stop();
    try std.testing.expect(!try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);
    try std.testing.expectError(error.LooperUnavailable, looper.scheduleTimer(&timer, 0, task));
}

test "Windows timer callback can cancel a due task and rearm for the next iteration" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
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
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var probe = Probe{ .looper = &looper };
    try looper.scheduleTimer(&probe.first, 0, .{ .context = &probe, .callback = Probe.run });
    try looper.scheduleTimer(&probe.other, 0, .{ .context = &probe, .callback = Probe.otherRun });
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expectEqual(@as(usize, 0), probe.other_calls);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.calls);
}

test "Windows dispatcher waits for the earlier timer deadline" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var later = io.Timer{};
    var earlier = io.Timer{};
    var probe = TimerProbe{ .caller_thread = std.Thread.getCurrentId() };
    const task: io.TimedTask = .{ .context = &probe, .callback = TimerProbe.run };
    try looper.scheduleTimer(&later, 5000, task);
    try looper.scheduleTimer(&earlier, 10, task);
    const start = source.core.monotonicNs();
    try std.testing.expect(try test_helpers.poll(&looper, 2000));
    const elapsed = source.core.monotonicNs() - start;
    // A generous bound distinguishes the timer deadline from the poll timeout.
    try std.testing.expect(elapsed < std.time.ns_per_s);
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expect(probe.ran_on_caller);
    looper.cancelTimer(&later);
}

test "Windows dispatcher shares the daemon wake event without spinning or losing a wake" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const c = source.ffi.io;
    const mux = c.pp_mux_create(1) orelse return error.MuxCreationFailed;
    defer c.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();

    // Commands already queued before entering the wait must remain observable.
    try std.testing.expect(c.pp_mux_wake(mux));
    try std.testing.expect(try test_helpers.poll(&looper, null));

    const Probe = struct {
        loop: *Looper,
        entered: std.atomic.Value(bool) = .init(false),
        done: std.atomic.Value(bool) = .init(false),
        alive: bool = false,
        failure: ?io.Failure = null,

        fn run(self: *@This()) void {
            self.entered.store(true, .release);
            self.alive = self.loop.loopOnce(&self.failure);
            self.done.store(true, .release);
        }
    };
    var probe = Probe{ .loop = &looper };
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

test "Windows timer replacement failure preserves the old task and token" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    var failing = std.testing.FailingAllocator.init(std.testing.allocator, .{});
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(failing.allocator(), .{ .mux = mux });
    defer looper.deinit();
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
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.calls);
    try std.testing.expect(probe.ran_on_caller);
}

test "Windows timer expiry cannot invoke a context after cancellation or stop" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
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
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
    try looper.scheduleTimer(&copied, 0, .{ .context = &probe, .callback = TimerProbe.run });
    try looper.stop();
    try std.testing.expect(!try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 0), probe.calls);
}
