// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const source = @import("source");
const ffi = source.ffi;

const io_c = ffi.io;

/// Each test owns the mux until after its looper is destroyed.
pub const Mux = struct {
    handle: io_c.pp_mux,

    pub fn init() !Mux {
        return .{ .handle = io_c.pp_mux_create(2) orelse return error.MuxCreationFailed };
    }

    pub fn deinit(self: Mux) void {
        io_c.pp_mux_free(self.handle);
    }

    pub fn signal(self: Mux) void {
        std.debug.assert(io_c.pp_mux_wake(self.handle));
    }

    pub fn reset(self: Mux) !void {
        try std.testing.expect(io_c.pp_mux_reset_wake(self.handle));
    }
};

/// Bound waits while advancing I/O synchronously on the test thread.
pub fn wait(loop: anytype, value: anytype, expected: usize) !void {
    for (0..500) |_| {
        if (value.load(.acquire) >= expected) return;
        if (!try poll(loop, 10)) return error.LooperStopped;
    }
    return error.Timeout;
}

/// A wake can end a poll before the timer is due. Drive the owner until
/// the callback runs, bounding the entire wait even across repeated wakes.
pub fn expectTimerCount(loop: *source.net_looper.Looper, count: *const usize, expected: usize) !void {
    const deadline = source.core.monotonicNs() + 2 * std.time.ns_per_s;
    while (count.* < expected) {
        const remaining = deadline -| source.core.monotonicNs();
        if (remaining == 0) break;
        const ms = try std.math.divCeil(u64, remaining, std.time.ns_per_ms);
        if (!try poll(loop, @intCast(ms))) return error.LooperStopped;
    }
    try std.testing.expectEqual(expected, count.*);
}

/// Preserve bounded polling while checking the explicit failure outcome.
pub fn poll(loop: anytype, max_wait_ms: ?u32) !bool {
    var failure: ?source.net_io.Failure = null;
    const owner = if (@typeInfo(@TypeOf(loop.*)) == .pointer) loop.* else loop;
    const impl = if (@hasField(@TypeOf(owner.*), "impl")) owner.impl else owner;
    const alive = impl.loopOnce(max_wait_ms, &failure);
    try std.testing.expect(failure == null);
    return alive;
}
