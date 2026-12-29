// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Abstractions around the way connections are created from
//! a module, provided that it supports creating a connection.

const std = @import("std");

const core = @import("../core/exports.zig");
const io = @import("io.zig");
const events_mod = @import("connection_events.zig");
const platform = @import("sandbox.zig");
const api = core.api;

pub const CreateError = std.mem.Allocator.Error || error{
    IdGeneration,
    IncompleteModule,
    MissingConnectionImplementation,
    UnsupportedCryptoBackend,
};

pub const StartError = std.mem.Allocator.Error || error{
    DNSResolutionFailure,
    Timeout,
    UnableToStart,
};

/// Reports whether a connection may move directly between two statuses.
pub fn canChangeStatus(
    current: api.ConnectionStatus,
    next: api.ConnectionStatus,
) bool {
    if (current == next) return false;
    return switch (current) {
        .disconnected => next == .connecting,
        .connecting => next == .connected or
            next == .disconnecting or
            next == .disconnected,
        .connected => next == .disconnecting or next == .disconnected,
        .disconnecting => next == .disconnected,
    };
}

/// Manages a set of supported implementations to pick the right
/// one to build a connection with. The goal of the registry is
/// to couple a module with a sandbox to establish a
/// physical `Connection`.
pub const ConnectionRegistry = struct {
    all_implementations: []ConnectionImplementation,

    pub fn init(
        allocator: std.mem.Allocator,
        all_implementations: []const ConnectionImplementation,
    ) error{OutOfMemory}!ConnectionRegistry {
        var implementations: std.ArrayList(ConnectionImplementation) = .empty;
        errdefer implementations.deinit(allocator);

        for (all_implementations) |impl| {
            if (implementationIndex(implementations.items, impl.moduleType())) |index| {
                implementations.items[index] = impl;
            } else {
                try implementations.append(allocator, impl);
            }
        }

        return .{
            .all_implementations = try implementations.toOwnedSlice(allocator),
        };
    }

    pub fn deinit(self: *const ConnectionRegistry, allocator: std.mem.Allocator) void {
        allocator.free(self.all_implementations);
    }

    pub fn implementation(
        self: ConnectionRegistry,
        module_type: api.ModuleType,
    ) ?ConnectionImplementation {
        const index = implementationIndex(self.all_implementations, module_type) orelse return null;
        return self.all_implementations[index];
    }

    pub fn createConnection(
        self: ConnectionRegistry,
        allocator: std.mem.Allocator,
        module: ConnectionModule,
        sandbox: platform.Sandbox,
    ) CreateError!Connection {
        const impl = self.implementation(module.typeOf()) orelse return error.MissingConnectionImplementation;
        return impl.createConnection(allocator, module, sandbox);
    }

    fn implementationIndex(
        implementations: []const ConnectionImplementation,
        module_type: api.ModuleType,
    ) ?usize {
        for (implementations, 0..) |impl, index| {
            if (impl.moduleType() == module_type) return index;
        }
        return null;
    }
};

pub const ConnectionImplementation = struct {
    ptr: ?*anyopaque = null,
    vtable: *const VTable,

    pub const Factory = *const fn (
        ?*anyopaque,
        std.mem.Allocator,
        ConnectionModule,
        platform.Sandbox,
    ) CreateError!Connection;

    pub const VTable = struct {
        module_type: *const fn (?*anyopaque) api.ModuleType,
        create_connection: Factory,
    };

    pub fn moduleType(self: ConnectionImplementation) api.ModuleType {
        return self.vtable.module_type(self.ptr);
    }

    pub fn createConnection(
        self: ConnectionImplementation,
        allocator: std.mem.Allocator,
        module: ConnectionModule,
        sandbox: platform.Sandbox,
    ) CreateError!Connection {
        return self.vtable.create_connection(self.ptr, allocator, module, sandbox);
    }
};

/// View over a module that can establish a connection.
pub const ConnectionModule = struct {
    /// Borrowed pointer into the owning profile.
    module: *const api.TaggedModule,

    /// Returns the schema id of the wrapped module.
    pub fn id(self: ConnectionModule) api.UUID {
        return api.moduleId(self.module);
    }

    /// Returns the module type represented by the tagged union case.
    pub fn typeOf(self: ConnectionModule) api.ModuleType {
        return api.moduleType(self.module);
    }

    /// Reports whether this module requires credentials at connection time.
    ///
    /// Only OpenVPN currently exposes this flag; WireGuard is never
    /// interactive.
    pub fn isInteractive(self: ConnectionModule) bool {
        return switch (self.module.*) {
            .OpenVPN => |*module| module.requires_interactive_credentials orelse false,
            .WireGuard => false,
            else => false,
        };
    }
};

/// Returns the first active connection-building module in profile order.
pub fn activeConnectionModule(profile: *const api.Profile) ?ConnectionModule {
    const module = api.findActiveConnectionModule(profile) orelse return null;
    return .{ .module = module };
}

/// Remote metadata for startup and looper rebind. Contains no I/O resources.
pub const RemoteDescriptor = struct {
    endpoint: ?io.SocketEndpoint = null,
};

/// A physical connection to a network service. A connection
/// may be started and stopped multiple times, and it emits
/// events through callbacks.
pub const Connection = struct {
    ptr: *anyopaque,
    vtable: *const VTable,
    /// Selects the daemon's responsibility for socket creation and packet I/O.
    daemon_io: DaemonIO,

    pub const DaemonIO = union(enum) {
        /// The connection manages its sockets and consumes the daemon's TUN.
        connection: struct {
            refresh: union(enum) {
                /// Shut down gracefully and establish a new session.
                restart,
                /// Attempt to resume the session. The implementation must release
                /// the replacement TUN if it cannot use it.
                rebind: *const fn (*anyopaque, io.TunDescriptor) StartError!bool,
            },
            /// Consume the initial TUN and release it if setup fails.
            commit: *const fn (*anyopaque, io.TunDescriptor) StartError!void,
        },
        /// The looper owns each link and TUN after successful attachment.
        looper: struct {
            refresh: union(enum) {
                /// Shut down gracefully and establish a new session.
                restart,
                /// Resume the session using remote metadata. The looper keeps
                /// both replacements until detach, even if this callback fails.
                rebind: *const fn (*anyopaque, RemoteDescriptor) StartError!bool,
            },
            /// Packets and sources are borrowed until the callback returns.
            /// Unconnected UDP supplies one source per packet. Other reads supply null.
            submit_packets: *const fn (*anyopaque, io.Side, io.Packets, ?[]const io.SocketAddress) io.ReadAction,
            io_failed: *const fn (*anyopaque, io.Side, io.Failure) void,
        },
    };

    pub const StartResult = union(enum) {
        /// Startup is pending. The connection reports the outcome through events.
        started,
        /// The caller must deinitialize info with the connection's allocator
        /// after processing the result, even if TUN installation fails.
        established: Events.Success,
        failed,
    };

    pub const ShutdownReason = union(enum) {
        explicit_stop,
        /// Graceful restart requested by needs_rebind.
        rebind,
        failure: Events.FailureDisposition,
    };

    pub const Event = events_mod.ConnectionEvent;
    pub const Events = events_mod.ConnectionEvents;

    pub const VTable = struct {
        /// Borrowed protocol endpoints, before DNS resolution. For looper I/O
        /// the worker copies these or uses an unconnected UDP socket for null.
        endpoints: *const fn (*anyopaque) ?[]const api.ExtendedEndpoint,
        /// For synchronous startup, return .established without emitting the event.
        /// The returned info belongs to the caller. Event listeners borrow it.
        start: *const fn (*anyopaque, RemoteDescriptor) StartError!StartResult,

        /// Called before the daemon detaches any remaining I/O. The protocol
        /// may send an exit notification and preserve retry state for stop().
        shutdown: *const fn (*anyopaque, ShutdownReason) void,
        stop: *const fn (*anyopaque) void,

        /// The protocol may request a refresh by emitting needs_rebind.
        /// Without replacement settings the daemon restarts the session.
        network_change: *const fn (*anyopaque, io.ReachabilityInfo) void,
        better_path: *const fn (*anyopaque) void,
        /// Releases the connection permanently and invalidates all copies of this handle.
        destroy: *const fn (*anyopaque) void,
    };

    pub fn endpoints(self: Connection) ?[]const api.ExtendedEndpoint {
        return self.vtable.endpoints(self.ptr);
    }

    /// The caller owns the slice. Hostname bytes belong to the connection.
    pub fn endpointHostnames(self: Connection, allocator: std.mem.Allocator) ![]const []const u8 {
        const remotes = self.endpoints() orelse return &.{};
        var names: std.ArrayList([]const u8) = .empty;
        errdefer names.deinit(allocator);
        next: for (remotes) |remote| {
            const name = std.mem.trimEnd(u8, remote.address, ".");
            const address = api.Address.parseRaw(name) orelse continue;
            if (address.isIPAddress()) continue;
            for (names.items) |existing| {
                if (std.ascii.eqlIgnoreCase(existing, address.raw)) continue :next;
            }
            try names.append(allocator, address.raw);
        }
        return names.toOwnedSlice(allocator);
    }

    pub fn start(
        self: Connection,
        remote: RemoteDescriptor,
    ) StartError!StartResult {
        return self.vtable.start(self.ptr, remote);
    }

    /// Consumes the TUN. The caller must not release it, regardless of the result.
    pub fn commit(self: Connection, tun: io.TunDescriptor) StartError!void {
        return self.daemon_io.connection.commit(self.ptr, tun);
    }

    /// An in-place refresh also requires settings in the needs_rebind event.
    pub fn supportsRebind(self: Connection) bool {
        return switch (self.daemon_io) {
            inline else => |callbacks| callbacks.refresh == .rebind,
        };
    }

    /// Consumes the replacement TUN. The caller must not release it,
    /// regardless of the result.
    pub fn rebindConnection(self: Connection, tun: io.TunDescriptor) StartError!bool {
        return self.daemon_io.connection.refresh.rebind(self.ptr, tun);
    }

    /// Notify the protocol after both replacements are attached. The looper
    /// remains responsible for cleanup regardless of the result.
    pub fn rebindLooper(self: Connection, remote: RemoteDescriptor) StartError!bool {
        return self.daemon_io.looper.refresh.rebind(self.ptr, remote);
    }

    pub fn shutdown(self: Connection, reason: ShutdownReason) void {
        self.vtable.shutdown(self.ptr, reason);
    }

    /// Releases connection-owned I/O and ends the session. No new events may
    /// be emitted until the next start(). Previously queued events may still arrive.
    pub fn stop(self: Connection) void {
        self.vtable.stop(self.ptr);
    }

    pub fn submitPackets(
        self: Connection,
        side: io.Side,
        packets: io.Packets,
        sources: ?[]const io.SocketAddress,
    ) io.ReadAction {
        return self.daemon_io.looper.submit_packets(self.ptr, side, packets, sources);
    }

    pub fn ioFailed(
        self: Connection,
        side: io.Side,
        failure: io.Failure,
    ) void {
        self.daemon_io.looper.io_failed(self.ptr, side, failure);
    }

    pub fn networkChange(
        self: Connection,
        reachability: io.ReachabilityInfo,
    ) void {
        self.vtable.network_change(self.ptr, reachability);
    }

    pub fn betterPath(self: Connection) void {
        self.vtable.better_path(self.ptr);
    }

    pub fn destroy(self: Connection) void {
        self.vtable.destroy(self.ptr);
    }
};
