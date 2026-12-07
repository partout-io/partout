// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");

const api = @import("api.zig");
const concurrency = @import("concurrency.zig");
const portable_c = @import("portable_c");
const privacy = @import("logging_privacy.zig");

// MARK: Public types and privacy helpers

/// Log severity values exposed through the C ABI.
pub const Level = enum(c_int) {
    /// Broken invariant or failure of the logging/runtime subsystem.
    fault = 0,
    /// An operation failed; include the cause and owning connection.
    err = 1,
    /// Connection lifecycle milestones and concise negotiated summaries.
    notice = 2,
    /// Useful state transitions during normal operation.
    info = 3,
    /// Protocol traces and detailed diagnostics; never routine counters.
    debug = 4,
};

/// Logger callback registered by the host application.
///
/// Profile UUID and unprefixed message are borrowed zero-terminated strings.
/// A null profile UUID denotes a global record.
pub const Callback = *const fn (
    ctx: ?*anyopaque,
    profile_id: ?[*:0]const u8,
    level: c_int,
    message: [*:0]const u8,
) callconv(.c) void;

pub const prepareArguments = privacy.prepareArguments;
pub const sensitive = privacy.sensitive;
pub const redacted_value = privacy.redacted_value;

// MARK: Connection context

/// Immutable identity copied across asynchronous execution boundaries.
/// A scope is thread-local and must be restored before returning to a caller.
pub const Context = struct {
    profile_id: ?[36:0]u8 = null,

    pub fn init(profile_id: api.UUID) Context {
        var id: [36:0]u8 = @splat(0);
        @memcpy(&id, &profile_id);
        return .{ .profile_id = id };
    }

    pub fn enter(self: Context) Scope {
        const previous = current_context;
        current_context = self;
        return .{ .previous = previous };
    }
};

pub const Scope = struct {
    previous: Context,

    pub fn leave(self: Scope) void {
        current_context = self.previous;
    }
};

threadlocal var current_context: Context = .{};

pub fn currentContext() Context {
    return current_context;
}

// MARK: Global configuration and lifecycle

var mutex: concurrency.Mutex = .{};
var log_dispatch: LogDispatch = .{};
var local_logger: ?LocalLogger = null;

/// Configures global logging state.
///
/// `private_data` records whether callers permit sensitive values in logs.
/// The optional callback receives the same processed text as local storage.
/// Flush before reinitializing; initialization replaces the local queue.
pub fn init(
    level: Level,
    private_data: bool,
    callback: ?Callback,
    callback_ctx: ?*anyopaque,
) void {
    mutex.lock();
    if (local_logger) |*previous| previous.deinit();
    local_logger = LocalLogger.init(std.heap.c_allocator, .{ .max_level = level }) catch unreachable;
    log_dispatch = .{
        .callback = callback,
        .callback_ctx = callback_ctx,
        .private_data = private_data,
        .generation = log_dispatch.generation +% 1,
    };
    mutex.unlock();

    write(.notice, "Partout initialized");
}

/// Resets global logging state to its disabled defaults.
pub fn deinit() void {
    mutex.lock();
    defer mutex.unlock();
    if (local_logger) |*logger| logger.deinit();
    local_logger = null;
    log_dispatch = .{ .generation = log_dispatch.generation +% 1 };
}

/// Reports whether logging sensitive values is currently allowed.
pub fn logsPrivateData() bool {
    mutex.lock();
    defer mutex.unlock();
    return log_dispatch.private_data;
}

/// Reports whether logging is initialized.
pub fn hasLogger() bool {
    mutex.lock();
    defer mutex.unlock();
    return local_logger != null;
}

// MARK: Writing messages

/// Writes a core log message.
///
/// The borrowed message remains valid for the duration of the callback.
pub fn write(level: Level, message: [:0]const u8) void {
    writeCString(level, message.ptr);
}

/// Formats and writes a core log message.
///
/// Registered models use compact public summaries, or full JSON with private
/// logging enabled. Sensitive values are otherwise replaced with `redacted_value`.
/// Adapted arguments use the `{s}` format specifier. Rejected levels
/// return before allocating or invoking any formatting helpers.
pub fn writef(level: Level, comptime fmt: []const u8, args: anytype) void {
    const dispatch = dispatchForLevel(@backingInt(level)) orelse return;
    var arena = std.heap.ArenaAllocator.init(std.heap.c_allocator);
    defer arena.deinit();
    const allocator = arena.allocator();
    const prepared = prepareArguments(
        allocator,
        args,
        dispatch.private_data,
    ) catch return;
    const message = allocator.printSentinel(fmt, prepared, 0) catch return;
    dispatch.emit(@backingInt(level), message.ptr);
}

/// Writes a borrowed C string to local storage and the runtime callback.
pub fn writeCString(level: Level, message: [*:0]const u8) void {
    partoutLog(@backingInt(level), message);
}

/// Forwards borrowed strings with explicit identity, without changing thread context.
/// A null profile ID denotes a global record. Strings live through the callback.
pub fn writeCStringWithProfile(profile_id: ?[*:0]const u8, level: Level, message: [*:0]const u8) void {
    const dispatch = dispatchForLevel(@backingInt(level)) orelse return;
    dispatch.emitWithProfile(profile_id, @backingInt(level), message);
}

pub fn writeAndFailDebug(message: [:0]const u8) void {
    write(.err, message);
    if (builtin.mode == .debug) {
        @panic(message);
    }
}

pub fn writefAndFailDebug(comptime fmt: []const u8, args: anytype) void {
    writef(.err, fmt, args);
    if (builtin.mode == .debug) {
        std.debug.panic(fmt, args);
    }
}

// MARK: Profile and duration formatting

/// Logs a profile using the structured layout of the legacy Apple runtime.
pub fn writeProfile(level: Level, profile: *const api.Profile) void {
    writef(level, "\tID: {s}", .{profile.id});
    writef(level, "\tName: {s}", .{profile.name});
    if (profile.behavior) |behavior| {
        writef(level, "\tBehavior: {any}", .{behavior});
    }
    writeProfileModules(level, profile);
}

/// Logs the modules in a profile in their declared order.
///
/// The prefix matches the profile logging used by the legacy Apple runtime:
/// `+` denotes an active module and `-` an inactive one. Module descriptions
/// follow the configured private-data policy used by `writef`.
pub fn writeProfileModules(level: Level, profile: *const api.Profile) void {
    write(level, "\tModules:");
    for (profile.modules) |*module| {
        const prefix: [:0]const u8 = if (api.isActiveProfileModule(
            profile,
            api.moduleId(module),
        )) "+" else "-";
        switch (module.*) {
            inline else => |*value, tag| writef(level, "\t\t{s} " ++ @tagName(tag) ++ "Module: {s}", .{ prefix, value }),
        }
    }
}

/// Writes a duration in seconds using a compact `h`, `m`, and `s`
/// representation.
pub fn logTimeSeconds(
    level: Level,
    comptime prefix: []const u8,
    seconds: f64,
) void {
    const total_seconds: u64 = if (seconds > 0) @intFromFloat(seconds) else 0;
    writeDuration(level, prefix, total_seconds);
}

/// Writes a duration in milliseconds using a compact `h`, `m`, and `s`
/// representation.
pub fn logTimeMs(
    level: Level,
    comptime prefix: []const u8,
    milliseconds: u64,
) void {
    writeDuration(level, prefix, milliseconds / 1000);
}

fn writeDuration(
    level: Level,
    comptime prefix: []const u8,
    total_seconds: u64,
) void {
    const dispatch = dispatchForLevel(@backingInt(level)) orelse return;
    const hours = total_seconds / 3600;
    const minutes = (total_seconds % 3600) / 60;
    const seconds = total_seconds % 60;
    var buffer: [prefix.len + 32]u8 = undefined;
    var writer = std.Io.Writer.fixed(&buffer);
    writer.print(prefix, .{}) catch unreachable;
    if (hours > 0) writer.print("{d}h", .{hours}) catch unreachable;
    if (minutes > 0) writer.print("{d}m", .{minutes}) catch unreachable;
    if (seconds > 0 or total_seconds == 0) writer.print("{d}s", .{seconds}) catch unreachable;
    writer.writeByte(0) catch unreachable;
    dispatch.emit(@backingInt(level), buffer[0 .. writer.end - 1 :0].ptr);
}

// MARK: Runtime C ABI

/// C ABI entry point used by foreign callers to forward a log message.
fn partoutLog(
    level: c_int,
    message: [*:0]const u8,
) callconv(.c) void {
    const dispatch = dispatchForLevel(level) orelse return;
    dispatch.emit(level, message);
}

// The runtime schedules flushing off packet-processing threads and owns the path.
fn partoutLogFlush(directory: [*:0]const u8) callconv(.c) bool {
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return false;
    if (logger.pending_bytes == 0) return true;
    var threaded = std.Io.Threaded.init(std.heap.c_allocator, .{});
    defer threaded.deinit();
    logger.flushDirectory(threaded.io(), std.mem.span(directory)) catch return false;
    return true;
}

comptime {
    @export(&partoutLog, .{ .name = "partout_log" });
    @export(&partoutLogFlush, .{ .name = "partout_log_flush" });
}

// MARK: Dispatch to local storage and the runtime

fn dispatchForLevel(level: c_int) ?LogDispatch {
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return null;
    if (level < 0 or level > @backingInt(logger.options.max_level)) return null;
    return log_dispatch;
}

// A dispatch is a snapshot of callback ownership and privacy. Formatting and
// callbacks run without the mutex; generation protects against reinitialization.
const LogDispatch = struct {
    callback: ?Callback = null,
    generation: u64 = 0,
    callback_ctx: ?*anyopaque = null,
    private_data: bool = false,

    fn emit(self: LogDispatch, level: c_int, message: [*:0]const u8) void {
        const context = current_context;
        const profile_id: ?[*:0]const u8 = if (context.profile_id) |*id| id else null;
        self.emitWithProfile(profile_id, level, message);
    }

    fn emitWithProfile(self: LogDispatch, profile_id: ?[*:0]const u8, level: c_int, message: [*:0]const u8) void {
        store: {
            mutex.lock();
            defer mutex.unlock();
            // Formatting may reinitialize logging; do not enqueue stale private text.
            if (self.generation != log_dispatch.generation) break :store;
            const logger = if (local_logger) |*value| value else break :store;
            var context: Context = .{};
            if (profile_id) |id| {
                const value = std.mem.span(id);
                if (value.len == 36) context = Context.init(value[0..36].*);
            }
            _ = logger.append(.{
                .timestamp_ms = @as(i64, portable_c.pp_time_unix_seconds()) * 1000,
                .level = @fromBackingInt(@intCast(level)),
                .context = context,
                .message = std.mem.span(message),
            }) catch false;
        }
        // Host code can reenter logging. Storage failures must not suppress it.
        if (self.callback) |callback| callback(self.callback_ctx, profile_id, level, message);
    }
};

// MARK: Local persistence

/// Independent bounded queue and rotating files. Callers redact messages,
/// serialize access, and schedule flushing away from packet processing.
pub const LocalLogger = struct {
    allocator: std.mem.Allocator,
    options: Options,
    pending: std.ArrayList([]u8) = .empty,
    pending_bytes: usize = 0,
    directory: ?[]u8 = null,
    file_sequence: u64 = 0,
    file_offset: u64 = 0,

    pub const Options = struct {
        max_level: Level = .info,
        max_pending_bytes: usize = 256 * 1024,
        max_file_bytes: u64 = 5 * 1024 * 1024,
        max_files: u64 = 3,
    };

    pub fn init(allocator: std.mem.Allocator, options: Options) !LocalLogger {
        if (options.max_pending_bytes == 0 or options.max_file_bytes == 0 or options.max_files == 0)
            return error.InvalidOptions;
        return .{ .allocator = allocator, .options = options };
    }

    /// Does not implicitly flush; flush before replacing the logger.
    pub fn deinit(self: *LocalLogger) void {
        for (self.pending.items) |text| self.allocator.free(text);
        self.pending.deinit(self.allocator);
        if (self.directory) |directory| self.allocator.free(directory);
        self.* = undefined;
    }

    /// Copies accepted messages. Filtered levels return before validation/allocation.
    pub fn append(self: *LocalLogger, record: struct {
        timestamp_ms: i64,
        level: Level,
        context: Context = .{},
        message: []const u8,
    }) !bool {
        if (@backingInt(record.level) > @backingInt(self.options.max_level)) return false;
        if (!std.unicode.utf8ValidateSlice(record.message) or
            std.mem.indexOfScalar(u8, record.message, '\r') != null)
            return error.InvalidMessage;
        const profile: []const u8 = if (record.context.profile_id) |*id| id[0..36] else "GLOBAL";
        const text = try self.allocator.print("{d} [{s}] [{s}] {s}\n", .{
            record.timestamp_ms, @tagName(record.level), profile, record.message,
        });
        errdefer self.allocator.free(text);
        if (text.len > self.options.max_pending_bytes) return error.RecordTooLarge;
        if (text.len > self.options.max_pending_bytes - self.pending_bytes) return error.PendingFull;
        try self.pending.append(self.allocator, text);
        self.pending_bytes += text.len;
        return true;
    }

    /// The directory is exclusively owned by this logger. Successful records are
    /// removed from the queue; retries overwrite from the last acknowledged file offset.
    /// This does not guarantee durability across process crashes or power loss.
    pub fn flushDirectory(self: *LocalLogger, io: std.Io, directory: []const u8) !void {
        if (self.pending_bytes == 0) return;
        const dir = try std.Io.Dir.cwd().createDirPathOpen(io, directory, .{ .open_options = .{ .iterate = true } });
        defer dir.close(io);
        const same_directory = if (self.directory) |previous| std.mem.eql(u8, previous, directory) else false;
        if (!same_directory) {
            // Discover the latest file only when opening a new destination.
            const owned_directory = try self.allocator.dupe(u8, directory);
            errdefer self.allocator.free(owned_directory);
            var file_sequence: u64 = 0;
            var iterator = dir.iterate();
            while (try iterator.next(io)) |entry| {
                if (entry.kind != .file) continue;
                if (parseFileSequence(entry.name)) |value| file_sequence = @max(file_sequence, value);
            }
            var buffer: [64]u8 = undefined;
            const file = try dir.createFile(io, try logFilename(&buffer, file_sequence), .{ .truncate = false });
            defer file.close(io);
            const file_offset = try file.length(io);
            if (self.directory) |previous| self.allocator.free(previous);
            self.directory = owned_directory;
            self.file_sequence = file_sequence;
            self.file_offset = file_offset;
        }
        try self.pruneFiles(io, dir);
        var written: usize = 0;
        defer {
            std.mem.copyForwards([]u8, self.pending.items, self.pending.items[written..]);
            self.pending.items.len -= written;
        }
        for (self.pending.items) |text| {
            // Oversized records stay intact in a file of their own.
            if (self.file_offset > 0 and (self.file_offset >= self.options.max_file_bytes or text.len > self.options.max_file_bytes - self.file_offset)) {
                self.file_sequence = try std.math.add(u64, self.file_sequence, 1);
                self.file_offset = 0;
            }
            if (self.file_offset == 0) try self.pruneFiles(io, dir);
            var buffer: [64]u8 = undefined;
            const file = try dir.createFile(io, try logFilename(&buffer, self.file_sequence), .{ .truncate = false });
            defer file.close(io);
            try file.writePositionalAll(io, text, self.file_offset);
            const end = try std.math.add(u64, self.file_offset, text.len);
            try file.setLength(io, end);
            self.file_offset = end;
            self.pending_bytes -= text.len;
            self.allocator.free(text);
            written += 1;
        }
    }

    fn logFilename(buffer: []u8, file_sequence: u64) ![]const u8 {
        return std.fmt.bufPrint(buffer, "partout-{d}.log", .{file_sequence});
    }

    fn parseFileSequence(name: []const u8) ?u64 {
        if (!std.mem.startsWith(u8, name, "partout-") or !std.mem.endsWith(u8, name, ".log")) return null;
        const digits = name[8 .. name.len - 4];
        if (digits.len == 0 or (digits.len > 1 and digits[0] == '0')) return null;
        for (digits) |digit| if (digit < '0' or digit > '9') return null;
        return std.fmt.parseInt(u64, digits, 10) catch null;
    }

    fn pruneFiles(self: *LocalLogger, io: std.Io, dir: std.Io.Dir) !void {
        var iterator = dir.iterate();
        while (try iterator.next(io)) |entry| {
            if (entry.kind != .file) continue;
            const file_sequence = parseFileSequence(entry.name) orelse continue;
            if (file_sequence < self.file_sequence and self.file_sequence - file_sequence >= self.options.max_files)
                try dir.deleteFile(io, entry.name);
        }
    }
};
