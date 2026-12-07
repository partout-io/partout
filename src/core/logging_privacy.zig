// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Stateless privacy formatting. The caller supplies the privacy policy.
const std = @import("std");
const util = @import("util.zig");
const gen = @import("api_generated.zig");
const manual = @import("api_manual.zig");

pub const redacted_value = "<redacted>";

/// Marks a value as sensitive for redaction when preparing log arguments.
pub fn sensitive(value: anytype) SensitiveValue(@TypeOf(value)) {
    return .{ .value = value };
}

fn SensitiveValue(comptime T: type) type {
    return struct {
        value: T,

        pub fn logging_formatter(
            allocator: std.mem.Allocator,
            wrapped: @This(),
        ) ![]const u8 {
            return formatExplicitSensitive(allocator, wrapped.value);
        }
    };
}

const LogFormat = union(enum) {
    declared,
    model: ModelAdapter,
    optional,
    array,
    dictionary,
    dereference,
};

pub fn prepareArguments(
    allocator: std.mem.Allocator,
    args: anytype,
    private_data: bool,
) !PreparedArguments(@TypeOf(args)) {
    const Args = @TypeOf(args);
    const args_info = @typeInfo(Args).@"struct";
    var prepared: PreparedArguments(Args) = undefined;
    inline for (args_info.field_names, args_info.field_types) |name, FieldType| {
        const value = @field(args, name);
        @field(prepared, name) = if (comptime logFormat(FieldType) != null)
            if (!private_data and isSensitive(FieldType))
                redacted_value
            else
                try forLog(allocator, value, private_data)
        else
            value;
    }
    return prepared;
}

fn PreparedArguments(comptime Args: type) type {
    const args_info = @typeInfo(Args).@"struct";
    var names: [args_info.field_names.len][]const u8 = undefined;
    var types: [args_info.field_names.len]type = undefined;
    for (args_info.field_names, args_info.field_types, 0..) |name, FieldType, index| {
        names[index] = name;
        types[index] = if (logFormat(FieldType) != null)
            []const u8
        else
            runtimeType(FieldType);
    }
    if (args_info.is_tuple) return @Tuple(&types);
    return @Struct(.auto, null, &names, &types, &@splat(.{}));
}

fn runtimeType(comptime T: type) type {
    return switch (@typeInfo(T)) {
        .comptime_int => i128,
        .comptime_float => f128,
        else => T,
    };
}

fn logFormat(comptime T: type) ?LogFormat {
    if (std.meta.hasFn(T, "logging_formatter")) return .declared;
    if (modelAdapter(T)) |adapter| return .{ .model = adapter };
    return switch (@typeInfo(T)) {
        .optional => |optional| if (logFormat(optional.child) != null)
            .optional
        else
            null,
        .array => |array| if (isCollectionElement(array.child))
            .array
        else
            null,
        .pointer => |pointer| switch (pointer.size) {
            .one => if (logFormat(pointer.child) != null)
                .dereference
            else
                null,
            .slice => if (isCollectionElement(pointer.child)) .array else null,
            .many, .c => null,
        },
        .@"struct" => if (isDictionary(T)) .dictionary else null,
        else => null,
    };
}

fn isSensitive(comptime T: type) bool {
    if (modelAdapter(T)) |adapter| return adapter != .summary;
    return switch (@typeInfo(T)) {
        .optional => |info| isSensitive(info.child),
        .pointer => |info| if (info.size == .one) isSensitive(info.child) else true,
        else => true,
    };
}

fn forLog(
    allocator: std.mem.Allocator,
    value: anytype,
    private_data: bool,
) ![]const u8 {
    const T = @TypeOf(value);
    const format = comptime logFormat(T) orelse
        @compileError("unsupported type passed to forLog()");
    return switch (format) {
        .declared => T.logging_formatter(allocator, value),
        .model => |adapter| formatWithAdapter(allocator, value, adapter, private_data),
        .optional => if (value) |unwrapped|
            forLog(allocator, unwrapped, private_data)
        else
            "null",
        .array => switch (@typeInfo(T)) {
            .array => formatArray(allocator, &value),
            .pointer => formatArray(allocator, value),
            else => @compileError("array log format requires an array or pointer type"),
        },
        .dictionary => formatDictionary(allocator, &value),
        .dereference => forLog(allocator, value.*, private_data),
    };
}

fn formatWithAdapter(
    allocator: std.mem.Allocator,
    value: anytype,
    comptime adapter: ModelAdapter,
    private_data: bool,
) ![]const u8 {
    return switch (adapter) {
        .raw => value.raw,
        .raw_alloc => value.rawAlloc(allocator),
        .pem => value.pem,
        .hex => value.hexAlloc(allocator),
        .ip_settings => formatIPSettings(allocator, value),
        .summary => if (private_data) util.encodeJsonValue(allocator, value) else modelSummary(allocator, value),
        .json => util.encodeJsonValue(allocator, value),
    };
}

fn formatExplicitSensitive(
    allocator: std.mem.Allocator,
    value: anytype,
) ![]const u8 {
    const T = @TypeOf(value);
    if (comptime logFormat(T) != null) return forLog(allocator, value, true);
    if (comptime isString(T)) return allocator.dupe(u8, value);
    return allocator.print("{any}", .{value});
}

fn formatIPSettings(
    allocator: std.mem.Allocator,
    value: anytype,
) ![]const u8 {
    var output: std.Io.Writer.Allocating = .init(allocator);
    errdefer output.deinit();
    const writer = &output.writer;
    try writer.writeAll("addrs ");
    try writeArray(writer, allocator, value.subnets);
    try writer.writeAll(", includedRoutes=");
    try writeArray(writer, allocator, value.included_routes);
    try writer.writeAll(", excludedRoutes=");
    try writeArray(writer, allocator, value.excluded_routes);
    return output.toOwnedSlice();
}

fn formatArray(
    allocator: std.mem.Allocator,
    values: anytype,
) ![]const u8 {
    var output: std.Io.Writer.Allocating = .init(allocator);
    errdefer output.deinit();
    try writeArray(&output.writer, allocator, values);
    return output.toOwnedSlice();
}

fn writeArray(
    writer: *std.Io.Writer,
    allocator: std.mem.Allocator,
    values: anytype,
) !void {
    try writer.writeByte('[');
    for (values, 0..) |value, index| {
        if (index > 0) try writer.writeAll(", ");
        try writeDebug(writer, allocator, value);
    }
    try writer.writeByte(']');
}

fn formatDictionary(
    allocator: std.mem.Allocator,
    dictionary: anytype,
) ![]const u8 {
    var output: std.Io.Writer.Allocating = .init(allocator);
    errdefer output.deinit();
    const writer = &output.writer;
    try writer.writeByte('[');
    var iterator = dictionary.iterator();
    var index: usize = 0;
    while (iterator.next()) |entry| : (index += 1) {
        if (index > 0) try writer.writeAll(", ");
        try writeDebug(writer, allocator, entry.key_ptr.*);
        try writer.writeAll(": ");
        try writeDebug(writer, allocator, entry.value_ptr.*);
    }
    try writer.writeByte(']');
    return output.toOwnedSlice();
}

fn writeDebug(
    writer: *std.Io.Writer,
    allocator: std.mem.Allocator,
    value: anytype,
) !void {
    if (comptime logFormat(@TypeOf(value)) != null) {
        try writer.writeAll(try forLog(allocator, value, true));
    } else if (comptime isString(@TypeOf(value))) {
        try writer.writeAll(value);
    } else {
        try writer.print("{any}", .{value});
    }
}

fn isCollectionElement(comptime T: type) bool {
    return logFormat(T) != null or isString(T);
}

fn isDictionary(comptime T: type) bool {
    if (!std.meta.hasFn(T, "iterator") or !@hasDecl(T, "Entry")) return false;
    return @hasField(T.Entry, "key_ptr") and @hasField(T.Entry, "value_ptr");
}

fn isString(comptime T: type) bool {
    return switch (@typeInfo(T)) {
        .array => |array| array.child == u8,
        .pointer => |pointer| switch (pointer.size) {
            .one => @typeInfo(pointer.child) == .array and
                @typeInfo(pointer.child).array.child == u8,
            .slice => pointer.child == u8,
            .many, .c => false,
        },
        else => false,
    };
}

const ModelAdapter = enum {
    raw,
    raw_alloc,
    pem,
    hex,
    ip_settings,
    summary,
    json,
};

// API models cannot retroactively declare a logging formatter. Keep their
// type identity and representation together in this comptime adapter registry.
const adapters = .{
    .{ manual.Address, ModelAdapter.raw },
    .{ manual.Endpoint, ModelAdapter.raw_alloc },
    .{ manual.ExtendedEndpoint, ModelAdapter.raw_alloc },
    .{ manual.OpenVPNCryptoContainer, ModelAdapter.pem },
    .{ manual.SecureData, ModelAdapter.hex },
    .{ manual.Subnet, ModelAdapter.raw_alloc },
    .{ manual.WireGuardKey, ModelAdapter.raw },
    .{ gen.IPSettings, ModelAdapter.ip_settings },
    .{ gen.DNSModule, ModelAdapter.summary },
    .{ gen.DNSModuleProtocolType, ModelAdapter.summary },
    .{ gen.DNSModuleProtocolTypeHttps, ModelAdapter.summary },
    .{ gen.DNSModuleProtocolTypeTls, ModelAdapter.summary },
    .{ gen.HTTPProxyModule, ModelAdapter.summary },
    .{ gen.IPModule, ModelAdapter.summary },
    .{ gen.OnDemandModule, ModelAdapter.summary },
    .{ gen.OpenVPNConfiguration, ModelAdapter.summary },
    .{ gen.OpenVPNCredentials, ModelAdapter.summary },
    .{ gen.OpenVPNModule, ModelAdapter.summary },
    .{ gen.OpenVPNObfuscationMethod, ModelAdapter.summary },
    .{ gen.OpenVPNObfuscationMethodObfuscate, ModelAdapter.summary },
    .{ gen.OpenVPNObfuscationMethodXormask, ModelAdapter.summary },
    .{ gen.OpenVPNStaticKey, ModelAdapter.summary },
    .{ gen.OpenVPNTLSWrap, ModelAdapter.summary },
    .{ gen.Profile, ModelAdapter.summary },
    .{ gen.Route, ModelAdapter.json },
    .{ gen.TaggedModule, ModelAdapter.summary },
    .{ gen.TunnelControllerOptions, ModelAdapter.summary },
    .{ gen.TunnelRemoteInfoWrapper, ModelAdapter.summary },
    .{ gen.WireGuardConfiguration, ModelAdapter.summary },
    .{ gen.WireGuardLocalInterface, ModelAdapter.summary },
    .{ gen.WireGuardModule, ModelAdapter.summary },
    .{ gen.WireGuardRemoteInterface, ModelAdapter.summary },
};

fn modelAdapter(comptime T: type) ?ModelAdapter {
    inline for (adapters) |entry| {
        if (T == entry[0]) return entry[1];
    }
    return null;
}

/// Public summaries expose structure, never names, addresses, credentials or keys.
/// Private logging uses complete JSON representations instead.
fn modelSummary(allocator: std.mem.Allocator, value: anytype) ![]const u8 {
    const T = @TypeOf(value);
    if (T == gen.Profile) return allocator.print("Profile(id={s}, modules={d}, active={d})", .{ value.id, value.modules.len, value.active_modules_ids.len });
    if (T == gen.TaggedModule) return switch (value) {
        inline else => |module| allocator.print("{s}Module(id={s})", .{ @tagName(value), module.id }),
    };
    if (T == gen.OpenVPNConfiguration) return allocator.print("OpenVPNConfiguration(remotes={d}, cipher={s}, credentials={})", .{
        if (value.remotes) |items| items.len else 0,
        if (value.cipher) |cipher| cipher.raw() else "default",
        value.auth_user_pass orelse false,
    });
    if (T == gen.WireGuardConfiguration) return allocator.print("WireGuardConfiguration(peers={d})", .{value.peers.len});
    const full_name = @typeName(T);
    const name = full_name[(std.mem.lastIndexOfScalar(u8, full_name, '.') orelse 0) + 1 ..];
    if (@typeInfo(T) == .@"struct" and @hasField(T, "id")) {
        return allocator.print("{s}(id={s})", .{ name, value.id });
    }
    return allocator.dupe(u8, name);
}
