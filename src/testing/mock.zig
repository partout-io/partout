// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const builtin = @import("builtin");
const std = @import("std");
const ffi = @import("../c/exports.zig");

const core = @import("../core/exports.zig");
const net = @import("../net/exports.zig");
const api = core.api;

pub const MockDaemonRuntime = struct {
    controller: MockTunnelController = .{},
    events: DaemonEventRecorder = .{},
    monitor: MockNetworkMonitor = .{},

    pub fn context(self: *MockDaemonRuntime, registry: *const net.ConnectionRegistry) net.DaemonContext {
        return .{
            .objects = .{
                .registry = registry,
                .controller = self.controller.interface(),
                .resolver = noopDNSResolver(),
                .factory = noopSocketFactory(),
                .monitor = self.monitor.interface(),
            },
            .options = .{ .events = self.events.events() },
        };
    }
};

pub fn noopTunnelController() net.TunnelController {
    return .{ .vtable = &noop_controller_vtable };
}

pub fn noopDNSResolver() net.DNSResolver {
    return .{
        .resolve_block = noop_resolver_block,
    };
}

fn noop_resolver_block(
    _: ?*anyopaque,
    allocator: std.mem.Allocator,
    _: []const u8,
    _: std.EnumSet(net.DNSResolver.Flag),
    _: ?net.ReachabilityInfo,
    _: u32,
) net.DNSResolver.Error![]net.DNSRecord {
    return allocator.alloc(net.DNSRecord, 0);
}

pub fn noopSocketFactory() net.SocketFactory {
    return .{ .vtable = &noop_socket_factory_vtable };
}

pub const noop_socket_factory_vtable = net.SocketFactory.VTable{
    .configure_sockets = noopConfigureSockets,
    .current_reachability = noopSocketFactoryCurrentReachability,
    .create = noopSocketFactoryCreate,
};

fn noopSocketFactoryCurrentReachability(_: ?*anyopaque) ?net.ReachabilityInfo {
    return null;
}

fn noopSocketFactoryCreate(
    _: ?*anyopaque,
    _: std.mem.Allocator,
    _: ?api.ExtendedEndpoint,
    _: u16,
    _: ?net.ReachabilityInfo,
    _: c_int,
) net.SocketFactory.Error!net.LinkDescriptor {
    return error.LinkNotActive;
}

const noop_controller_vtable = net.TunnelController.VTable{
    .set_tunnel_settings = noopSetTunnelSettings,
    .report_snapshot = noopReportSnapshot,
    .set_environment_value = noopSetEnvironmentValue,
    .clear_tunnel_settings = noopClearTunnelSettings,
    .set_reasserting = noopSetReasserting,
    .cancel_tunnel_connection = noopCancelTunnelConnection,
};

fn noopSetTunnelSettings(_: ?*anyopaque, _: api.TunnelRemoteInfoWrapper) net.TunnelController.Error!*net.TunWrapper {
    return error.TunNotAvailable;
}

fn noopConfigureSockets(_: ?*anyopaque, _: []const net.SocketDescriptor) net.SocketFactory.Error!void {}

fn noopReportSnapshot(_: ?*anyopaque, _: api.TunnelSnapshot) void {}

fn noopSetEnvironmentValue(_: ?*anyopaque, _: []const u8, _: ?[]const u8) void {}

fn noopClearTunnelSettings(_: ?*anyopaque, _: bool) void {}

fn noopSetReasserting(_: ?*anyopaque, _: bool) void {}

fn noopCancelTunnelConnection(_: ?*anyopaque, _: ?api.PartoutErrorPair) void {}

pub const DaemonEventRecorder = struct {
    connection_status: ?api.ConnectionStatus = null,
    statuses: [16]api.ConnectionStatus = undefined,
    status_count: usize = 0,
    has_data_count: bool = false,
    data_count: api.DataCount = .{},
    last_error_code: ?api.PartoutErrorCode = null,
    last_error_raw: [256]u8 = undefined,
    last_error_len: usize = 0,
    remove_count: usize = 0,

    pub fn events(self: *DaemonEventRecorder) net.DaemonEvents {
        return .{
            .ctx = self,
            .status = recordConnectionStatus,
            .last_error = recordLastErrorCode,
            .data_count = recordDataCount,
            .remove_key = recordRemove,
        };
    }

    pub fn statusHistory(self: *const DaemonEventRecorder) []const api.ConnectionStatus {
        return self.statuses[0..self.status_count];
    }
};

fn recordConnectionStatus(ptr: *anyopaque, status: api.ConnectionStatus) void {
    const self: *DaemonEventRecorder = @ptrCast(@alignCast(ptr));
    self.connection_status = status;
    if (self.status_count < self.statuses.len) {
        self.statuses[self.status_count] = status;
        self.status_count += 1;
    }
}

fn recordDataCount(ptr: *anyopaque, data_count: api.DataCount) void {
    const self: *DaemonEventRecorder = @ptrCast(@alignCast(ptr));
    self.has_data_count = true;
    self.data_count = data_count;
}

fn recordLastErrorCode(ptr: *anyopaque, err_pair: api.PartoutErrorPair) void {
    const self: *DaemonEventRecorder = @ptrCast(@alignCast(ptr));
    const raw = if (err_pair.sub_code) |sub_code|
        std.fmt.bufPrint(&self.last_error_raw, "{s}.{s}", .{ err_pair.code.raw(), sub_code }) catch unreachable
    else
        std.fmt.bufPrint(&self.last_error_raw, "{s}", .{err_pair.code.raw()}) catch unreachable;
    self.last_error_len = raw.len;
    self.last_error_code = err_pair.code;
}

fn recordRemove(ptr: *anyopaque, key: net.DaemonEventKey) void {
    const self: *DaemonEventRecorder = @ptrCast(@alignCast(ptr));
    self.remove_count += 1;
    switch (key) {
        .connection_status => self.connection_status = null,
        .data_count => {
            self.has_data_count = false;
            self.data_count = .{};
        },
        .last_error_code => self.last_error_code = null,
    }
}

fn snapshotTunnelSettings(info: api.TunnelRemoteInfoWrapper) MockTunnelController.LastTunnelSettings {
    var snapshot = MockTunnelController.LastTunnelSettings{
        .original_module_id = info.original_module_id,
        .profile_module_count = info.profile.modules.len,
        .profile_active_module_count = info.profile.active_modules_ids.len,
        .module_count = if (info.modules) |modules| modules.len else 0,
    };
    const modules = info.modules orelse return snapshot;
    for (modules) |*module| {
        switch (module.*) {
            .DNS => |*dns| {
                snapshot.has_dns_module = true;
                snapshot.dns_server_count = dns.servers.len;
                const count = @min(dns.servers.len, snapshot.dns_servers.len);
                for (dns.servers[0..count], 0..) |server, index| {
                    copyFixedString(&snapshot.dns_servers[index], &snapshot.dns_server_lens[index], server.raw);
                }
            },
            else => {},
        }
    }
    return snapshot;
}

fn copyFixedString(buffer: *[64]u8, len: *usize, value: []const u8) void {
    len.* = @min(buffer.len, value.len);
    @memcpy(buffer[0..len.*], value[0..len.*]);
}

pub const MockTunnelController = struct {
    pub const SnapshotBlock = struct {
        entered: std.atomic.Value(bool) = .init(false),
        release: std.atomic.Value(bool) = .init(false),
    };

    pub const LastTunnelSettings = struct {
        original_module_id: api.UUID,
        profile_module_count: usize,
        profile_active_module_count: usize,
        module_count: usize,
        has_dns_module: bool = false,
        dns_server_count: usize = 0,
        dns_server_lens: [4]usize = @splat(0),
        dns_servers: [4][64]u8 = undefined,

        pub fn dnsServer(self: *const LastTunnelSettings, index: usize) []const u8 {
            return self.dns_servers[index][0..self.dns_server_lens[index]];
        }
    };

    set_tunnel_settings_count: usize = 0,
    set_tunnel_settings_error: ?net.TunnelController.Error = null,
    clear_tunnel_settings_count: usize = 0,
    report_snapshot_count: usize = 0,
    set_environment_value_count: usize = 0,
    remove_environment_value_count: usize = 0,
    snapshot_block: ?*SnapshotBlock = null,
    tun: TunStats = .{},
    last_settings_info: ?api.TunnelRemoteInfoWrapper = null,
    last_settings: ?LastTunnelSettings = null,
    reasserting: bool = false,
    cancel_count: usize = 0,
    last_cancel_code: ?api.PartoutErrorCode = null,
    last_cancel_raw: [256]u8 = undefined,
    last_cancel_len: usize = 0,

    pub fn interface(self: *MockTunnelController) net.TunnelController {
        return .{
            .ptr = self,
            .vtable = &mock_controller_vtable,
        };
    }
};

const mock_controller_vtable = net.TunnelController.VTable{
    .set_tunnel_settings = mockSetTunnelSettings,
    .report_snapshot = mockReportSnapshot,
    .set_environment_value = mockSetEnvironmentValue,
    .clear_tunnel_settings = mockClearTunnelSettings,
    .set_reasserting = mockSetReasserting,
    .cancel_tunnel_connection = mockCancelTunnelConnection,
};

fn mockSetTunnelSettings(ptr: ?*anyopaque, info: api.TunnelRemoteInfoWrapper) net.TunnelController.Error!*net.TunWrapper {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    self.set_tunnel_settings_count += 1;
    self.last_settings_info = info;
    self.last_settings = snapshotTunnelSettings(info);
    if (self.set_tunnel_settings_error) |err| return err;
    return createTrackedTun(std.testing.allocator, &self.tun);
}

pub const TunStats = struct {
    last_fd: ?net.FileDescriptor = null,
    cleanups: usize = 0,

    pub fn descriptor(self: *TunStats, allocator: std.mem.Allocator) !net.TunDescriptor {
        const tun = try createTrackedTun(allocator, self);
        errdefer tun.destroy();
        return try tun.tunDescriptor();
    }
};

/// Callback TUN backed by the platform mux wake descriptor.
pub const MockTun = struct {
    const c = ffi.io;
    const Packet = struct {
        bytes: [128]u8 = undefined,
        length: usize = 0,
    };
    signal: c.pp_mux = null,
    mutex: core.Mutex = .{},
    owned: bool = false,
    stats: ?*TunStats = null,
    cleanups: usize = 0,
    writes: usize = 0,
    block_after: ?usize = null,
    short_write: bool = false,
    read_error: bool = false,
    packets: [4]Packet = @splat(.{}),
    head: usize = 0,
    size: usize = 0,

    pub fn descriptor(self: *MockTun) !net.TunDescriptor {
        const tun = try self.wrap(std.testing.allocator);
        errdefer tun.destroy();
        return try tun.tunDescriptor();
    }

    pub fn wrap(self: *MockTun, allocator: std.mem.Allocator) error{ OutOfMemory, InvalidArgs }!*net.TunWrapper {
        self.signal = c.pp_mux_create(1) orelse return error.OutOfMemory;
        errdefer c.pp_mux_free(self.signal);
        const wrapper = try net.TunWrapper.create(allocator, null);
        errdefer wrapper.destroy();
        wrapper.tun = c.pp_tun_wrap_callbacks(self, &.{
            .read = read,
            .write = write,
            .close = close,
            .watch = watch,
        }) orelse return error.InvalidArgs;
        return wrapper;
    }

    fn from(raw: ?*anyopaque) *MockTun {
        return @ptrCast(@alignCast(raw.?));
    }

    fn close(raw: ?*anyopaque) callconv(.c) void {
        const self = from(raw);
        c.pp_mux_free(self.signal);
        self.mutex.deinit();
        self.cleanups += 1;
        if (self.stats) |stats| stats.cleanups += 1;
        if (self.owned) std.testing.allocator.destroy(self);
    }

    fn watch(raw: ?*anyopaque) callconv(.c) isize {
        const fd = c.pp_mux_wake_descriptor(from(raw).signal);
        return if (builtin.os.tag == .windows) @bitCast(@intFromPtr(fd)) else fd;
    }

    pub fn send(self: *MockTun, bytes: []const u8) bool {
        self.mutex.lock();
        defer self.mutex.unlock();
        if (self.size == self.packets.len) return false;
        const packet = &self.packets[(self.head + self.size) % self.packets.len];
        @memcpy(packet.bytes[0..bytes.len], bytes);
        packet.length = bytes.len;
        self.size += 1;
        return c.pp_mux_wake(self.signal);
    }

    fn read(raw: ?*anyopaque, bytes: [*c]u8, capacity: usize) callconv(.c) c_int {
        const self = from(raw);
        self.mutex.lock();
        defer self.mutex.unlock();
        if (self.read_error) return -1;
        if (self.size == 0) return c.PartoutIOWouldBlock;
        const packet = &self.packets[self.head];
        if (packet.length > capacity) return -1;
        @memcpy(bytes[0..packet.length], packet.bytes[0..packet.length]);
        self.size -= 1;
        self.head = (self.head + 1) % self.packets.len;
        if (self.size == 0) _ = c.pp_mux_reset_wake(self.signal);
        return @intCast(packet.length);
    }

    fn write(raw: ?*anyopaque, _: [*c]const u8, size: usize) callconv(.c) c_int {
        const self = from(raw);
        if (self.short_write) return 0;
        if (self.writes == self.block_after) return c.PPIOErrorNoBufs;
        self.writes += 1;
        return @intCast(size);
    }
};

pub fn createTun(allocator: std.mem.Allocator) error{ OutOfMemory, InvalidArgs }!*net.TunWrapper {
    return createTrackedTun(allocator, null);
}

fn createTrackedTun(allocator: std.mem.Allocator, stats: ?*TunStats) error{ OutOfMemory, InvalidArgs }!*net.TunWrapper {
    const tun = try std.testing.allocator.create(MockTun);
    errdefer std.testing.allocator.destroy(tun);
    tun.* = .{ .owned = true, .stats = stats };
    const wrapper = try tun.wrap(allocator);
    if (stats) |tracker| tracker.last_fd = wrapper.muxDescriptor();
    return wrapper;
}

fn mockReportSnapshot(ptr: ?*anyopaque, snapshot: api.TunnelSnapshot) void {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    self.report_snapshot_count += 1;
    if (self.snapshot_block) |block| {
        block.entered.store(true, .release);
        while (!block.release.load(.acquire)) {
            std.Thread.yield() catch {};
        }
    }
    _ = snapshot;
}

fn mockSetEnvironmentValue(ptr: ?*anyopaque, _: []const u8, value: ?[]const u8) void {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    if (value != null) {
        self.set_environment_value_count += 1;
    } else {
        self.remove_environment_value_count += 1;
    }
}

fn mockClearTunnelSettings(ptr: ?*anyopaque, with_kill_switch: bool) void {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    self.clear_tunnel_settings_count += 1;
    self.last_settings_info = null;
    self.last_settings = null;
    _ = with_kill_switch;
}

fn mockSetReasserting(ptr: ?*anyopaque, reasserting: bool) void {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    self.reasserting = reasserting;
}

fn mockCancelTunnelConnection(ptr: ?*anyopaque, err_pair: ?api.PartoutErrorPair) void {
    const self: *MockTunnelController = @ptrCast(@alignCast(ptr.?));
    self.cancel_count += 1;
    self.last_cancel_len = 0;
    self.last_cancel_code = null;
    if (err_pair) |value| {
        const raw = if (value.sub_code) |sub_code|
            std.fmt.bufPrint(&self.last_cancel_raw, "{s}.{s}", .{ value.code.raw(), sub_code }) catch unreachable
        else
            std.fmt.bufPrint(&self.last_cancel_raw, "{s}", .{value.code.raw()}) catch unreachable;
        self.last_cancel_len = raw.len;
        self.last_cancel_code = value.code;
    }
}

pub const MockNetworkMonitor = struct {
    reachable: bool = true,
    start_count: usize = 0,
    stop_count: usize = 0,
    event_handler: ?net.NetworkMonitor.EventHandler = null,

    pub fn interface(self: *MockNetworkMonitor) net.NetworkMonitor {
        return .{
            .ptr = self,
            .vtable = &mock_monitor_vtable,
        };
    }

    pub fn setReachable(self: *MockNetworkMonitor, reachable: bool) void {
        var info = std.mem.zeroes(net.ReachabilityInfo);
        info.reachable = reachable;
        self.onReachability(info);
    }

    pub fn onReachability(self: *MockNetworkMonitor, reachability: net.ReachabilityInfo) void {
        self.reachable = reachability.reachable;
        if (self.event_handler) |handler| {
            handler.onReachability(reachability);
        }
    }

    pub fn onBetterPath(self: *const MockNetworkMonitor) void {
        if (self.event_handler) |handler| {
            handler.onBetterPath();
        }
    }
};

const mock_monitor_vtable = net.NetworkMonitor.VTable{
    .start_observing = mockStartObserving,
    .stop_observing = mockStopObserving,
    .set_event_handler = mockSetMonitorEventHandler,
    .is_reachable = mockIsReachable,
};

fn mockStartObserving(ptr: ?*anyopaque) void {
    const self: *MockNetworkMonitor = @ptrCast(@alignCast(ptr.?));
    self.start_count += 1;
}

fn mockStopObserving(ptr: ?*anyopaque) void {
    const self: *MockNetworkMonitor = @ptrCast(@alignCast(ptr.?));
    self.stop_count += 1;
}

fn mockSetMonitorEventHandler(ptr: ?*anyopaque, handler: ?net.NetworkMonitor.EventHandler) void {
    const self: *MockNetworkMonitor = @ptrCast(@alignCast(ptr.?));
    self.event_handler = handler;
}

fn mockIsReachable(ptr: ?*anyopaque) bool {
    const self: *MockNetworkMonitor = @ptrCast(@alignCast(ptr.?));
    return self.reachable;
}

pub fn dnsOnlyProfileJson() [:0]const u8 {
    return
    \\{
    \\  "version": 2,
    \\  "id": "00000000-0000-4000-8000-000000000000",
    \\  "name": "DNS only",
    \\  "modules": [
    \\    {
    \\      "type": "DNS",
    \\      "value": {
    \\        "id": "11111111-1111-4111-8111-111111111111",
    \\        "protocolType": { "type": "cleartext" },
    \\        "servers": ["1.1.1.1", "9.9.9.9"]
    \\      }
    \\    }
    \\  ],
    \\  "activeModulesIds": ["11111111-1111-4111-8111-111111111111"]
    \\}
    ;
}

pub fn connectionProfileJson() [:0]const u8 {
    return
    \\{
    \\  "version": 2,
    \\  "id": "00000000-0000-4000-8000-000000000000",
    \\  "name": "Connection",
    \\  "modules": [
    \\    {
    \\      "type": "OpenVPN",
    \\      "value": {
    \\        "id": "44444444-4444-4444-8444-444444444444",
    \\        "configuration": {}
    \\      }
    \\    }
    \\  ],
    \\  "activeModulesIds": ["44444444-4444-4444-8444-444444444444"]
    \\}
    ;
}
