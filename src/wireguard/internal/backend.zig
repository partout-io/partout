// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const builtin = @import("builtin");
const std = @import("std");

const ffi = @import("../../c/exports.zig");
const core = @import("../../core/exports.zig");
const net = @import("../../net/exports.zig");
const log = core.logging;
const portable_c = ffi.portable;
const io_c = ffi.io;

const wireguard_c = @import("wireguard_c");

pub const Error = std.mem.Allocator.Error || error{
    BackendUnavailable,
    CannotLocateTunnelFileDescriptor,
    TransportFailure,
};

pub const StartTunnel = struct {
    profile_id: ?core.api.UUID = null,
    tun: *net.TunWrapper,
    ifname: []const u8,

    pub fn descriptor(self: StartTunnel) ?net.FileDescriptor {
        return self.tun.muxDescriptor();
    }
};

pub const StartTunnelPassive = struct {
    profile_id: ?core.api.UUID = null,
    link: wireguard_c.wg_passive_link,
    tun: wireguard_c.wg_passive_tun,
    context: *anyopaque,
};

pub const Backend = struct {
    ptr: ?*anyopaque = null,
    vtable: *const VTable,

    pub const VTable = struct {
        turn_on: *const fn (?*anyopaque, std.mem.Allocator, [:0]const u8, StartTunnel) Error!i32 = struct {
            fn call(_: ?*anyopaque, _: std.mem.Allocator, _: [:0]const u8, _: StartTunnel) Error!i32 {
                return error.TransportFailure;
            }
        }.call,
        turn_on_passive: *const fn (?*anyopaque, std.mem.Allocator, [:0]const u8, StartTunnelPassive) Error!i32 = struct {
            fn call(_: ?*anyopaque, _: std.mem.Allocator, _: [:0]const u8, _: StartTunnelPassive) Error!i32 {
                return error.TransportFailure;
            }
        }.call,
        turn_off: *const fn (?*anyopaque, i32) void,
        get_config: *const fn (?*anyopaque, std.mem.Allocator, i32) Error!?[]u8,
        set_config: *const fn (?*anyopaque, std.mem.Allocator, i32, [:0]const u8) Error!i64,
        socket_descriptors: *const fn (?*anyopaque, std.mem.Allocator, i32) Error![]net.SocketDescriptor,
        bump_sockets: *const fn (?*anyopaque, i32, bool) void,
        send_keepalives: *const fn (?*anyopaque, i32) void = struct {
            fn call(_: ?*anyopaque, _: i32) void {
                unreachable;
            }
        }.call,
        disable_roaming: *const fn (?*anyopaque, i32) void,
        complete_io: ?*const fn (usize, u32, i32) callconv(.c) void = null,
    };

    pub fn turnOn(
        self: Backend,
        allocator: std.mem.Allocator,
        settings: [:0]const u8,
        start: StartTunnel,
    ) Error!i32 {
        return self.vtable.turn_on(self.ptr, allocator, settings, start);
    }

    pub fn turnOnPassive(
        self: Backend,
        allocator: std.mem.Allocator,
        settings: [:0]const u8,
        start: StartTunnelPassive,
    ) Error!i32 {
        return self.vtable.turn_on_passive(self.ptr, allocator, settings, start);
    }

    pub fn turnOff(self: Backend, handle: i32) void {
        self.vtable.turn_off(self.ptr, handle);
    }

    pub fn getConfig(
        self: Backend,
        allocator: std.mem.Allocator,
        handle: i32,
    ) Error!?[]u8 {
        return self.vtable.get_config(self.ptr, allocator, handle);
    }

    pub fn setConfig(
        self: Backend,
        allocator: std.mem.Allocator,
        handle: i32,
        settings: [:0]const u8,
    ) Error!i64 {
        return self.vtable.set_config(self.ptr, allocator, handle, settings);
    }

    pub fn socketDescriptors(
        self: Backend,
        allocator: std.mem.Allocator,
        handle: i32,
    ) Error![]net.SocketDescriptor {
        return self.vtable.socket_descriptors(self.ptr, allocator, handle);
    }

    pub fn bumpSockets(self: Backend, handle: i32, sync: bool) void {
        self.vtable.bump_sockets(self.ptr, handle, sync);
    }

    pub fn sendKeepalives(self: Backend, handle: i32) void {
        self.vtable.send_keepalives(self.ptr, handle);
    }

    pub fn disableRoaming(self: Backend, handle: i32) void {
        self.vtable.disable_roaming(self.ptr, handle);
    }
};

pub fn goBackend() Backend {
    return .{ .vtable = &go_backend_vtable };
}

const go_backend_vtable = Backend.VTable{
    .turn_on = cTurnOn,
    .turn_on_passive = cTurnOnPassive,
    .turn_off = cTurnOff,
    .get_config = cGetConfig,
    .set_config = cSetConfig,
    .socket_descriptors = cSocketDescriptors,
    .bump_sockets = cBumpSockets,
    .send_keepalives = cSendKeepalives,
    .disable_roaming = cDisableRoaming,
    .complete_io = wireguard_c.pp_wg_complete_io,
};

fn cTurnOn(
    _: ?*anyopaque,
    _: std.mem.Allocator,
    settings: [:0]const u8,
    start: StartTunnel,
) Error!i32 {
    if (wireguard_c.pp_wg_init() != 0) return error.BackendUnavailable;
    var profile_buffer: [36:0]u8 = @splat(0);
    const profile_id: ?[*:0]const u8 = if (start.profile_id) |id| blk: {
        @memcpy(&profile_buffer, &id);
        break :blk &profile_buffer;
    } else null;

    const fd = start.descriptor() orelse return error.CannotLocateTunnelFileDescriptor;
    if (builtin.os.tag == .windows) {
        const io = wireguard_c.wg_active_io{
            .tun = start.tun.tun,
            .read_event = @intFromPtr(fd),
            .read = cReadTun,
            .write = cWriteTun,
            .physical_interfaces = io_c.pp_tun_physical_interfaces,
        };
        return wireguard_c.pp_wg_turn_on(settings.ptr, &io, cLog, profile_id);
    }
    return wireguard_c.pp_wg_turn_on(settings.ptr, fd, cLog, profile_id);
}

fn cReadTun(tun: ?*anyopaque, dst: [*c]u8, len: usize) callconv(.c) c_int {
    return io_c.pp_tun_read(@ptrCast(tun), dst, len);
}

fn cWriteTun(tun: ?*anyopaque, src: [*c]const u8, len: usize) callconv(.c) c_int {
    return io_c.pp_tun_write(@ptrCast(tun), src, len);
}

fn cLog(
    profile_id: [*c]const u8,
    level: c_int,
    message: [*c]const u8,
) callconv(.c) void {
    if (message == null) return;
    const message_z: [*:0]const u8 = @ptrCast(message);
    log.writeCStringWithProfile(@ptrCast(profile_id), if (level == 1) .err else .debug, message_z);
}

fn cTurnOff(_: ?*anyopaque, handle: i32) void {
    wireguard_c.pp_wg_turn_off(handle);
}

fn cGetConfig(
    _: ?*anyopaque,
    allocator: std.mem.Allocator,
    handle: i32,
) Error!?[]u8 {
    const c_config = wireguard_c.pp_wg_get_config(handle) orelse return null;
    defer portable_c.pp_free(c_config);
    return try allocator.dupe(u8, std.mem.span(c_config));
}

fn cSetConfig(
    _: ?*anyopaque,
    _: std.mem.Allocator,
    handle: i32,
    settings: [:0]const u8,
) Error!i64 {
    return wireguard_c.pp_wg_set_config(handle, settings.ptr);
}

fn cSocketDescriptors(
    _: ?*anyopaque,
    allocator: std.mem.Allocator,
    handle: i32,
) Error![]net.SocketDescriptor {
    if (@hasDecl(wireguard_c, "pp_wg_get_socket_v4") and @hasDecl(wireguard_c, "pp_wg_get_socket_v6")) {
        // These accessors exist on Android only. The host must protect both
        // UDP sockets from being routed back into the VPN.
        var descriptors: std.ArrayList(net.SocketDescriptor) = .empty;
        errdefer descriptors.deinit(allocator);
        const v4 = wireguard_c.pp_wg_get_socket_v4(handle);
        if (v4 >= 0) try descriptors.append(allocator, v4);
        const v6 = wireguard_c.pp_wg_get_socket_v6(handle);
        if (v6 >= 0) try descriptors.append(allocator, v6);
        return try descriptors.toOwnedSlice(allocator);
    }
    return try allocator.alloc(net.SocketDescriptor, 0);
}

fn cBumpSockets(_: ?*anyopaque, handle: i32, sync: bool) void {
    wireguard_c.pp_wg_bump_sockets(handle, sync);
}

fn cDisableRoaming(_: ?*anyopaque, handle: i32) void {
    wireguard_c.pp_wg_tweak_mobile_roaming(handle);
}

fn cTurnOnPassive(_: ?*anyopaque, _: std.mem.Allocator, settings: [:0]const u8, start: StartTunnelPassive) Error!i32 {
    if (wireguard_c.pp_wg_init() != 0) return error.BackendUnavailable;
    var profile_buffer: [36:0]u8 = @splat(0);
    const profile_id: ?[*:0]const u8 = if (start.profile_id) |id| blk: {
        @memcpy(&profile_buffer, &id);
        break :blk &profile_buffer;
    } else null;
    return wireguard_c.pp_wg_turn_on_passive(settings.ptr, &start.link, &start.tun, start.context, cLog, profile_id);
}

fn cSendKeepalives(_: ?*anyopaque, handle: i32) void {
    wireguard_c.pp_wg_send_keepalives(handle);
}
