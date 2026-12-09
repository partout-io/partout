// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Partout provides a framework to build network profiles in a cross-platform
//! and implementation-agnostic fashion. Your application should be split into a
//! main app, acting as a controller, and a tunnel daemon, that performs the
//! low-level operations that modify the device network settings. The way the app
//! and the daemon speak to each other, and how the network configurations are
//! committed and maintained, are taken care of by Partout.

const std = @import("std");
const builtin = @import("builtin");
const build_options = @import("build_options");

const abi = @import("abi/exports.zig");
const ffi = @import("c/exports.zig");
const core = @import("core/exports.zig");
const version = @import("version.zig");
const wireguard = if (build_options.wireguard) @import("wireguard/exports.zig") else struct {};
const api = core.api;
const partout_c = abi.partout_c;
const portable_c = ffi.portable;
const log = core.logging;
const util = core.util;

pub const panic = std.debug.FullPanic(panicHandler);

const allocator = std.heap.c_allocator;

var daemon_runtime: ?*abi.DaemonRuntime = null;
var daemon_process_lock: DaemonProcessLock = .{};

const DaemonProcessLock = struct {
    mutex: core.Mutex = .{},
    condition: core.Condition = .{},
    is_locked: bool = false,

    fn prepare(self: *DaemonProcessLock) void {
        self.mutex.lock();
        defer self.mutex.unlock();
        self.is_locked = true;
    }

    fn wait(self: *DaemonProcessLock) void {
        self.mutex.lock();
        defer self.mutex.unlock();
        while (self.is_locked) {
            self.condition.wait(&self.mutex);
        }
    }

    fn release(self: *DaemonProcessLock) void {
        self.mutex.lock();
        defer self.mutex.unlock();
        self.is_locked = false;
        self.condition.broadcast();
    }
};

/// Prints at most a 4096-char message (0-terminated).
fn panicHandler(message: []const u8, _: ?usize) noreturn {
    var buffer: [4097]u8 = undefined;
    const message_length = @min(message.len, buffer.len - 1);
    @memcpy(buffer[0..message_length], message[0..message_length]);
    buffer[message_length] = 0;
    portable_c.pp_panic(buffer[0..message_length :0].ptr);
    @trap();
}

pub export fn partout_version() callconv(.c) [*:0]const u8 {
    return version.number.ptr;
}

pub export fn partout_log_init(args_pointer: ?*const partout_c.partout_log_options) callconv(.c) void {
    const args = args_pointer orelse return;
    var options = log.LocalLogger.default_options;
    options.max_level = api.LogLevel.parseFromRaw(args.level) orelse .debug;
    options.max_age = if (args.max_age_seconds) |value| value.* else null;
    if (args.format) |value| options.format = std.mem.span(value);
    if (args.max_file_bytes != 0) options.max_size = args.max_file_bytes;
    if (args.max_history_lines != 0) options.max_buffered_lines = args.max_history_lines;
    if (args.max_history_bytes != 0) options.max_history_bytes = args.max_history_bytes;
    if (args.max_pending_bytes != 0) options.max_pending_bytes = args.max_pending_bytes;
    log.init(options, args.private_data, args.callback, args.ctx);
}

pub export fn partout_import_profile(
    c_text: ?[*:0]const u8,
    c_profile_id: ?[*:0]const u8,
    c_name: ?[*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    const text_ptr = c_text orelse return null;

    var parse_error_info: api.ParseErrorInfo = .{};
    defer parse_error_info.deinit(allocator);
    const import_context = core.ImportContext.init(&parse_error_info, null);
    const profile_json = importProfile(text_ptr, c_profile_id, c_name, c_module_import_context, &parse_error_info) catch |err| return switch (err) {
        error.InvalidContext => {
            log.writef(.err, "Unable to parse import context: {s}", .{@errorName(err)});
            return abi.errorPayloadAllocZ(allocator, .{ .code = .decoding }, null);
        },
        else => |import_error| abi.importErrorPayloadAllocZ(allocator, import_error, import_context),
    };

    return abi.successPayloadAllocZ(allocator, profile_json.ptr);
}

pub export fn partout_import_profile_raw(
    c_text: ?[*:0]const u8,
    c_profile_id: ?[*:0]const u8,
    c_name: ?[*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    const text_ptr = c_text orelse return null;
    const profile_json = importProfile(text_ptr, c_profile_id, c_name, c_module_import_context, null) catch return null;
    return profile_json.ptr;
}

fn importProfile(
    text_ptr: [*:0]const u8,
    c_profile_id: ?[*:0]const u8,
    c_name: ?[*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
    parse_error_info: ?*api.ParseErrorInfo,
) (abi.ImportAndEncodeError || error{InvalidContext})![:0]u8 {
    const profile_id = if (c_profile_id) |id|
        core.parseId(util.borrowedCString(id)) orelse return error.InvalidProfile
    else
        null;
    var importer = try abi.Importer.init(allocator);
    defer importer.deinit(allocator);
    var module_context = try parseModuleImportContext(c_module_import_context);
    defer if (module_context) |*context| context.deinit(allocator);
    var profile = try importer.decodeProfile(
        allocator,
        util.borrowedCString(text_ptr),
        if (c_name) |name| util.borrowedCString(name) else null,
        if (module_context) |*context| context else null,
        parse_error_info,
    );
    defer profile.deinit(allocator);
    if (profile_id) |id| profile.id = id;
    return api.encodeProfileZ(allocator, &profile);
}

pub export fn partout_import_module(
    c_text: ?[*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    const text_ptr = c_text orelse return null;
    var parse_error_info: api.ParseErrorInfo = .{};
    defer parse_error_info.deinit(allocator);
    const import_context = core.ImportContext.init(&parse_error_info, null);
    const module_json = importModule(text_ptr, c_module_import_context, &parse_error_info) catch |err| return switch (err) {
        error.InvalidContext => {
            log.writef(.err, "Unable to parse import context: {s}", .{@errorName(err)});
            return abi.errorPayloadAllocZ(allocator, .{ .code = .decoding }, null);
        },
        else => |import_error| abi.importErrorPayloadAllocZ(allocator, import_error, import_context),
    };
    return abi.successPayloadAllocZ(allocator, module_json.ptr);
}

pub export fn partout_import_module_raw(
    c_text: ?[*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    const text_ptr = c_text orelse return null;
    const module_json = importModule(text_ptr, c_module_import_context, null) catch return null;
    return module_json.ptr;
}

fn importModule(
    text_ptr: [*:0]const u8,
    c_module_import_context: ?[*:0]const u8,
    parse_error_info: ?*api.ParseErrorInfo,
) (abi.ImportAndEncodeError || error{InvalidContext})![:0]u8 {
    var importer = try abi.Importer.init(allocator);
    defer importer.deinit(allocator);
    var module_context = try parseModuleImportContext(c_module_import_context);
    defer if (module_context) |*context| context.deinit(allocator);
    if (module_context) |*context| {
        return importer.importModuleWithContext(allocator, util.borrowedCString(text_ptr), context, parse_error_info);
    }
    const import_context = core.ImportContext.init(parse_error_info, null);
    return importer.importModule(allocator, util.borrowedCString(text_ptr), import_context);
}

fn parseModuleImportContext(c_context: ?[*:0]const u8) (error{ OutOfMemory, InvalidContext })!?api.ModuleImportContext {
    const context_ptr = c_context orelse return null;
    return api.ModuleImportContext.parse(allocator, util.borrowedCString(context_ptr)) catch |err| return switch (err) {
        error.OutOfMemory => error.OutOfMemory,
        else => error.InvalidContext,
    };
}

pub export fn partout_export_module(
    c_json: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    const json_ptr = c_json orelse return null;

    var importer = abi.Importer.init(allocator) catch return null;
    defer importer.deinit(allocator);

    const module = api.TaggedModule.parse(
        allocator,
        util.borrowedCString(json_ptr),
    ) catch |err| {
        log.writef(.err, "Unable to parse module: {s}", .{@errorName(err)});
        return null;
    };
    defer module.deinit(allocator);
    return importer.exportModule(allocator, &module) catch |err| {
        log.writef(.err, "Unable to export module: {s}", .{@errorName(err)});
        return null;
    };
}

pub export fn partout_wireguard_genkey() callconv(.c) ?[*:0]u8 {
    if (!build_options.wireguard) {
        log.write(.fault, "WireGuard is not implemented");
        return null;
    }
    return wireguard.generatePrivateKey(allocator) catch return null;
}

pub export fn partout_wireguard_pubkey(
    c_key: ?[*:0]const u8,
) callconv(.c) ?[*:0]u8 {
    if (!build_options.wireguard) {
        log.write(.fault, "WireGuard is not implemented");
        return null;
    }
    const key_ptr = c_key orelse return null;
    return wireguard.derivePublicKey(
        allocator,
        core.util.borrowedCString(key_ptr),
    ) catch return null;
}

pub export fn partout_tun_wrap_fd(fd: c_int, owned: bool) callconv(.c) partout_c.partout_tun {
    if (comptime !@hasDecl(ffi.io, "pp_tun_wrap_fd")) return null;
    return @ptrCast(ffi.io.pp_tun_wrap_fd(fd, owned));
}

pub export fn partout_tun_wrap_callbacks(ctx: ?*anyopaque, callbacks: [*c]const partout_c.partout_tun_callbacks) callconv(.c) partout_c.partout_tun {
    if (comptime !@hasDecl(ffi.io, "pp_tun_wrap_callbacks")) return null;
    if (callbacks == null) return null;
    return @ptrCast(ffi.io.pp_tun_wrap_callbacks(ctx, @ptrCast(callbacks)));
}

pub export fn partout_daemon_start(
    args_pointer: ?*const partout_c.partout_daemon_start_args,
) callconv(.c) c_int {
    const args = args_pointer orelse return partout_c.PartoutCompletionCodeArgs;
    var releases_bindings = true;
    defer if (releases_bindings) releaseDaemonBindings(args.bindings);
    if (daemon_runtime != null) return mapErrorToCode(error.AlreadyStarted);

    var error_info: api.JsonErrorInfo = .{};
    var options = abi.DaemonOptions.init(allocator, args.*, &error_info) catch |err| {
        if (error_info.key) |key| {
            log.writef(.err, "Unable to parse profile: {s}, {s}", .{ @errorName(err), key });
        } else {
            log.writef(.err, "Unable to parse profile: {s}", .{@errorName(err)});
        }
        return partout_c.PartoutCompletionCodeArgs;
    };

    const runtime = abi.DaemonRuntime.init(allocator, options, args.bindings) catch |err| {
        options.deinit(allocator);
        return mapErrorToCode(err);
    };

    // Take ownership of the bindings now that the runtime exists
    releases_bindings = false;

    log.write(.debug, "partout_daemon_start: runtime.start entered");
    runtime.start() catch |err| {
        log.writef(.err, "partout_daemon_start: runtime.start failed: {s}", .{@errorName(err)});
        runtime.stop();
        runtime.destroy(allocator);
        return mapErrorToCode(err);
    };
    log.write(.debug, "partout_daemon_start: runtime.start returned");
    const is_daemon = runtime.options.is_daemon;
    if (is_daemon) daemon_process_lock.prepare();
    daemon_runtime = runtime;
    if (is_daemon) daemon_process_lock.wait();
    return partout_c.PartoutCompletionCodeOK;
}

pub export fn partout_daemon_hold() callconv(.c) void {
    const runtime = daemon_runtime orelse return;
    runtime.hold();
}

pub export fn partout_daemon_stop() callconv(.c) void {
    const runtime = daemon_runtime orelse return;
    const is_daemon = runtime.options.is_daemon;
    runtime.stop();
    runtime.destroy(allocator);
    daemon_runtime = null;
    if (is_daemon) daemon_process_lock.release();
}

fn releaseDaemonBindings(bindings: ?*const partout_c.partout_daemon_bindings) void {
    const value = bindings orelse return;
    const release = value.release orelse return;
    release(@constCast(value));
}

fn mapErrorToCode(err: abi.RuntimeError) c_int {
    log.writef(.err, "Unable to start daemon: {s}", .{@errorName(err)});
    return switch (err) {
        error.OutOfMemory => partout_c.PartoutCompletionCodeMemory,
        error.InvalidArgs => partout_c.PartoutCompletionCodeArgs,
        else => partout_c.PartoutCompletionCodeFailure,
    };
}

test "version export returns the version number" {
    try std.testing.expectEqualStrings(version.number, std.mem.span(partout_version()));
}
