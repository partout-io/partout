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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();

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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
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
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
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

const WindowsWriteProbe = struct {
    looper: *Looper,
    failures: usize = 0,
    code: ?c_int = null,
    detach_on_failure: bool = true,

    fn failed(context: ?*anyopaque, failure: io.Failure) void {
        const self: *WindowsWriteProbe = @ptrCast(@alignCast(context.?));
        self.failures += 1;
        self.code = failure.io.code;
        if (self.detach_on_failure) self.looper.detach(.link) catch unreachable;
    }
};

test "Windows looper owns attachments and routes socket write failure" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
    var producer: WindowsProducer = .{};
    var capability = producer.capability();
    capability.unconnected = true;
    const socket = try io.SocketWrapper.wrap(std.testing.allocator, &capability);
    var transferred = false;
    defer if (!transferred) socket.destroy();
    var probe = WindowsWriteProbe{ .looper = &looper };
    const packets = [_]io.Packet{"payload"};
    try std.testing.expect(!looper.isLinkAttached());
    try std.testing.expect(!looper.isTunAttached());
    try std.testing.expectError(error.SideNotAttached, looper.write(&packets, .link, null));
    try looper.attach(.{
        .pair = .{ .link = socket },
        .on_failure = .{ .context = &probe, .callback = WindowsWriteProbe.failed },
    });
    transferred = true;
    try std.testing.expect(looper.isLinkAttached());
    try std.testing.expect(!looper.isTunAttached());
    try std.testing.expectError(error.SideAlreadyAttached, looper.attach(.{ .pair = .{ .link = socket } }));
    try std.testing.expectError(error.MissingDestination, looper.write(&packets, .link, null));
    // A synchronous transport failure must wait for poll before dispatch.
    producer.write_status = -2147024809; // E_INVALIDARG
    var destination = std.mem.zeroes(io.SocketAddress);
    destination.family = 6;
    destination.address[15] = 1;
    destination.port = 1194;
    try looper.write(&packets, .link, destination);
    try std.testing.expectEqual(@as(usize, 0), probe.failures);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.failures);
    try std.testing.expect(probe.code != null);
    try std.testing.expect(!looper.isLinkAttached());
    try std.testing.expect((try looper.flushWrites(.link)) == null);
}

const WindowsRejectedReceiver = struct {
    calls: usize = 0,

    fn receive(raw: ?*anyopaque, _: [*c]const u8, _: usize, _: [*c]const io.SocketAddress, _: i32) callconv(.c) bool {
        const self: *WindowsRejectedReceiver = @ptrCast(@alignCast(raw.?));
        self.calls += 1;
        return false;
    }
};

test "Windows transport failures return asynchronously through the looper" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
    var producer: WindowsProducer = .{};
    var capability = producer.capability();
    capability.unconnected = true;
    const socket = try io.SocketWrapper.wrap(std.testing.allocator, &capability);
    var transferred = false;
    defer if (!transferred) socket.destroy();
    var probe = WindowsWriteProbe{ .looper = &looper, .detach_on_failure = false };
    var rejected: WindowsRejectedReceiver = .{};
    try looper.attach(.{
        .pair = .{ .link = socket },
        .on_failure = .{ .context = &probe, .callback = WindowsWriteProbe.failed },
    });
    transferred = true;
    // A rejected duplicate registration must preserve the original callback/context.
    try std.testing.expectError(error.ReceiveSetupFailed, socket.setOnReceive(WindowsRejectedReceiver.receive, &rejected));
    var destination = std.mem.zeroes(io.SocketAddress);
    destination.family = 4;
    destination.address[0] = 127;
    destination.address[3] = 1;
    destination.port = 1194;
    try std.testing.expectEqual(@as(i32, 0), socket.write("payload", destination));
    // Native completion arrives separately from submission. Core dispatch must
    // still wait for poll and retain the original receiver after rejection.
    producer.write_status = -2147467259; // E_FAIL
    _ = producer.send("", producer.write_status);
    try std.testing.expectEqual(@as(usize, 0), probe.failures);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.failures);
    try std.testing.expectEqual(@as(usize, 0), rejected.calls);
    try std.testing.expect(probe.code.? != 0);
    // A terminal failure remains visible to subsequent submissions, until stop
    // replaces it with cancellation. Neither path restarts the native writer.
    const failed = socket.write("after failure", destination);
    try std.testing.expectEqual(probe.code.?, failed);
    socket.stopWrites();
    const stopped = socket.write("after stop", destination);
    try std.testing.expectEqual(@as(i32, -2147467260), stopped); // E_ABORT
    try looper.detach(.link);
    try std.testing.expect(!looper.isLinkAttached());
}

const WindowsDetachProbe = struct {
    looper: *Looper,
    caller_thread: std.Thread.Id,
    ran_on_caller: bool = false,
    detached: bool = false,
    failures: usize = 0,
    reads: usize = 0,

    fn read(context: ?*anyopaque, _: io.Packets, _: ?[]const io.SocketAddress) anyerror!io.ReadAction {
        const self: *WindowsDetachProbe = @ptrCast(@alignCast(context.?));
        self.ran_on_caller = self.caller_thread == std.Thread.getCurrentId();
        self.reads += 1;
        if (self.reads == 1) return .pause;
        if (self.reads == 2) return .keep;
        try self.looper.detach(.link);
        self.detached = true;
        return .keep;
    }
    fn failed(context: ?*anyopaque, _: io.Failure) void {
        const self: *WindowsDetachProbe = @ptrCast(@alignCast(context.?));
        self.failures += 1;
    }
};

test "Windows receive resumes and detaches its side on the looper thread" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    var producer: WindowsProducer = .{};
    var capability = producer.capability();
    const socket = try io.SocketWrapper.wrap(std.testing.allocator, &capability);
    var transferred = false;
    defer if (!transferred) socket.destroy();
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
    var probe = WindowsDetachProbe{ .looper = &looper, .caller_thread = std.Thread.getCurrentId() };
    try looper.attach(.{
        .pair = .{ .link = socket },
        .on_read = .{ .context = &probe, .callback = WindowsDetachProbe.read },
        .on_failure = .{ .context = &probe, .callback = WindowsDetachProbe.failed },
    });
    transferred = true;
    try std.testing.expect(producer.send("x", 0));
    try std.testing.expectEqual(@as(usize, 0), probe.reads);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.reads);
    // Input admitted while the consumer is paused must wait until resume.
    _ = producer.send("y", 0);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.reads);
    try looper.resumeReading(.link);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.reads);
    try std.testing.expect(producer.resumes > 0);
    _ = producer.send("z", 0);
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expect(probe.detached);
    try std.testing.expect(!looper.isLinkAttached());
    try std.testing.expect(probe.ran_on_caller);
    try std.testing.expectError(error.SideNotAttached, looper.write(&.{"after detach"}, .link, null));
    try std.testing.expect(producer.released);
    try std.testing.expect(producer.callback == null);
    try std.testing.expectEqual(@as(usize, 0), probe.failures);
}

const WindowsAdmissionProbe = struct {
    reads: usize = 0,
    failures: usize = 0,

    fn read(raw: ?*anyopaque, packets: io.Packets, _: ?[]const io.SocketAddress) anyerror!io.ReadAction {
        const self: *WindowsAdmissionProbe = @ptrCast(@alignCast(raw.?));
        if (self.reads == 0) {
            try std.testing.expectEqualStrings("pause", packets[0]);
            self.reads += 1;
            return .pause;
        }
        try std.testing.expectEqualStrings("resumed", packets[0]);
        self.reads += 1;
        return .keep;
    }

    fn failed(raw: ?*anyopaque, _: io.Failure) void {
        const self: *WindowsAdmissionProbe = @ptrCast(@alignCast(raw.?));
        self.failures += 1;
    }
};

// Exercises native producer admission without requiring a VPN channel host.
const WindowsProducer = struct {
    const c = source.ffi.io;
    callback: c.partout_transport_receive = null,
    context: ?*anyopaque = null,
    released: bool = false,
    write_status: i32 = 0,
    resumes: usize = 0,

    fn subscribe(raw: ?*anyopaque, callback: c.partout_transport_receive, context: ?*anyopaque) callconv(.c) bool {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        if (callback != null and self.callback != null) return false;
        self.callback = callback;
        self.context = context;
        return true;
    }
    fn release(raw: ?*anyopaque) callconv(.c) void {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        self.callback = null;
        self.context = null;
        self.released = true;
    }
    fn @"resume"(raw: ?*anyopaque) callconv(.c) bool {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        self.resumes += 1;
        return true;
    }
    fn stop(raw: ?*anyopaque) callconv(.c) void {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        self.write_status = -2147467260; // E_ABORT
    }
    fn write(raw: ?*anyopaque, _: [*c]const u8, _: usize, _: [*c]const c.partout_socket_address) callconv(.c) i32 {
        const self: *@This() = @ptrCast(@alignCast(raw.?));
        return self.write_status;
    }
    fn address(_: ?*anyopaque, _: [*c]c.partout_socket_address) callconv(.c) bool {
        return false;
    }
    fn send(self: *@This(), bytes: []const u8, code: i32) bool {
        return self.callback.?(self.context, bytes.ptr, bytes.len, null, code);
    }
    fn capability(self: *@This()) c.partout_transport {
        return .{
            .context = self,
            .release = release,
            .subscribe = subscribe,
            .@"resume" = @"resume",
            .stop = stop,
            .write = write,
            .local_address = address,
            .unconnected = false,
        };
    }
    fn pair(native: *c.partout_transport, side: io.Side) !io.DescriptorPair {
        return switch (side) {
            .link => .{ .link = try io.SocketWrapper.wrap(std.testing.allocator, native) },
            .tun => .{ .tun = try io.TunWrapper.create(std.testing.allocator, @ptrCast(native)) },
        };
    }
};

test "Windows transport wrap rejects each missing callback without taking ownership" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    inline for (.{ io.SocketWrapper, io.TunWrapper }) |Wrapper| {
        inline for (.{ "release", "subscribe", "resume", "stop", "write", "local_address" }) |field| {
            var producer: WindowsProducer = .{};
            var capability = producer.capability();
            @field(capability, field) = null;
            try std.testing.expectError(error.InvalidArgs, Wrapper.wrap(std.testing.allocator, &capability));
            try std.testing.expect(!producer.released);
        }
    }
}

test "Windows transport wrap preserves valid callbacks and releases on destroy" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const Receiver = struct {
        fn receive(raw: ?*anyopaque, bytes: [*c]const u8, size: usize, _: [*c]const source.ffi.io.partout_socket_address, code: i32) callconv(.c) bool {
            const received: *bool = @ptrCast(@alignCast(raw.?));
            received.* = code == 0 and std.mem.eql(u8, bytes[0..size], "packet");
            return received.*;
        }
    };
    inline for (.{ io.SocketWrapper, io.TunWrapper }) |Wrapper| {
        var producer: WindowsProducer = .{};
        var capability = producer.capability();
        var received = false;
        {
            const wrapper = try Wrapper.wrap(std.testing.allocator, &capability);
            defer wrapper.destroy();
            try std.testing.expect(!producer.released);
            try wrapper.setOnReceive(Receiver.receive, &received);
            try std.testing.expect(producer.send("packet", 0));
            try std.testing.expect(received);
            try wrapper.resumeReading();
            try std.testing.expectEqual(@as(i32, 0), wrapper.write("packet", null));
            try std.testing.expectError(error.LibcFailure, wrapper.localAddress());
            wrapper.stopWrites();
            try wrapper.setOnReceive(null, null);
            try std.testing.expect(producer.callback == null);
        }
        try std.testing.expect(producer.released);
    }
}

test "Windows paused TUN drops new input but admits failures and resumes delivery" {
    if (builtin.os.tag != .windows or !source.winrt_enabled) return error.SkipZigTest;
    const mux = source.ffi.io.pp_mux_create(2) orelse return error.MuxCreationFailed;
    defer source.ffi.io.pp_mux_free(mux);
    var looper = try Looper.init(std.testing.allocator, .{ .mux = mux });
    defer looper.deinit();
    var mailbox: test_helpers.Mailbox = .{ .looper = &looper };
    mailbox.bind();
    defer mailbox.deinit();
    var probe: WindowsAdmissionProbe = .{};
    var producer: WindowsProducer = .{};
    var capability = producer.capability();
    try looper.attach(.{
        .pair = try WindowsProducer.pair(&capability, .tun),
        .on_read = .{ .context = &probe, .callback = WindowsAdmissionProbe.read },
        .on_failure = .{ .context = &probe, .callback = WindowsAdmissionProbe.failed },
    });
    try std.testing.expect(producer.send("pause", 0));
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    for (0..10000) |_| {
        try std.testing.expect(!producer.send("paused", 0));
    }
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.reads);

    const native_failure: i32 = -2147467260; // E_ABORT
    try std.testing.expect(!producer.send("", native_failure));
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 1), probe.failures);
    try std.testing.expectEqual(@as(usize, 1), probe.reads);

    try looper.resumeReading(.tun);
    try std.testing.expect(producer.send("resumed", 0));
    try std.testing.expect(try test_helpers.poll(&looper, 0));
    try std.testing.expectEqual(@as(usize, 2), probe.reads);
    try looper.detach(.tun);
    try std.testing.expect(producer.callback == null);
    try std.testing.expect(producer.released);
}
