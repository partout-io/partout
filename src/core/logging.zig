// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");

const api = @import("api.zig");
const concurrency = @import("concurrency.zig");
const partout_c = @import("partout_c");
const portable_c = @import("portable_c");
const privacy = @import("logging_privacy.zig");
const uuid = @import("uuid.zig");
const util = @import("util.zig");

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
/// Context and its strings, including the formatted message, are borrowed.
/// A null context or profile UUID denotes a global record.
const Callback = *const fn (
    ctx: ?*anyopaque,
    level: c_int,
    context: ?*const partout_c.partout_log_context,
    message: [*:0]const u8,
) callconv(.c) void;

const prepareArguments = privacy.prepareArguments;
pub const sensitive = privacy.sensitive;
pub const redacted_value = privacy.redacted_value;

// MARK: Connection context

/// Sets thread-local identity until the returned scope is left.
pub fn enter(profile_id: ?api.UUID) Scope {
    return enterContext(if (profile_id) |id| .{ .profile_id = id } else null);
}

pub fn enterContext(context: ?api.LogContext) Scope {
    const previous = current_context;
    current_context = context;
    return .{ .previous = previous };
}

const Scope = struct {
    previous: ?api.LogContext,

    pub fn leave(self: Scope) void {
        current_context = self.previous;
    }
};

threadlocal var current_context: ?api.LogContext = null;

pub fn currentContext() ?api.LogContext {
    return current_context;
}

// MARK: Global configuration and lifecycle

var mutex: concurrency.Mutex = .{};
var log_dispatch: LogDispatch = .{};
var local_logger: ?LocalLogger = null;

/// Configures global logging state.
///
/// `private_data` records whether callers permit sensitive values in logs.
/// The output callback receives the configured line format without a newline.
/// Flush before reinitializing; initialization replaces the local queue.
pub fn init(
    options: LocalLogger.Options,
    private_data: bool,
    callback: ?Callback,
    callback_ctx: ?*anyopaque,
) void {
    mutex.lock();
    if (local_logger) |*previous| previous.deinit();
    local_logger = LocalLogger.init(std.heap.c_allocator, options) catch unreachable;
    log_dispatch = .{
        .generation = log_dispatch.generation +% 1,
        .private_data = private_data,
        .callback = callback,
        .callback_ctx = callback_ctx,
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

/// Reports whether an active logging destination is configured.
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
    const prepared = prepareArguments(allocator, args, dispatch.private_data) catch return;
    const message = allocator.printSentinel(fmt, prepared, 0) catch return;
    dispatch.emit(currentLogLine(@backingInt(level), message));
}

/// Writes a borrowed C string to local storage and the runtime callback.
pub fn writeCString(level: Level, message: [*:0]const u8) void {
    partoutLogAppend(@backingInt(level), null, message);
}

/// Forwards borrowed strings with explicit identity, without changing thread context.
/// A null profile ID denotes a global record. Strings live through the callback.
pub fn writeCStringWithProfile(profile_id: ?[*:0]const u8, level: Level, message: [*:0]const u8) void {
    const context: partout_c.partout_log_context = .{ .profile_id = profile_id, .category = null };
    partoutLogAppend(@backingInt(level), &context, message);
}

pub fn writeAndFailDebug(message: [:0]const u8) void {
    write(.err, message);
    if (builtin.mode == .debug) {
        @panic(message);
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
fn writeProfileModules(level: Level, profile: *const api.Profile) void {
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
    dispatch.emit(currentLogLine(@backingInt(level), buffer[0 .. writer.end - 1 :0]));
}

// MARK: Runtime C ABI

/// C ABI entry point used by foreign callers to forward a log message.
fn partoutLogAppend(
    level: c_int,
    context: ?*const partout_c.partout_log_context,
    message: [*:0]const u8,
) callconv(.c) void {
    const dispatch = dispatchForLevel(level) orelse return;
    var line = currentLogLine(level, std.mem.span(message));
    if (context) |value| {
        var log_context: api.LogContext = .{};
        if (value.category) |category| {
            log_context.category = std.mem.span(category);
        }
        if (value.profile_id) |id| {
            const profile_id = std.mem.span(id);
            if (profile_id.len == uuid.string_length) {
                log_context.profile_id = profile_id[0..uuid.string_length].*;
            }
        }

        line.context = null;
        if (log_context.category != null or log_context.profile_id != null) {
            line.context = log_context;
        }
    }
    dispatch.emit(line);
}

fn partoutLogUpdate(raw_level: c_int, private_data: bool) callconv(.c) bool {
    const level = std.enums.fromInt(Level, raw_level) orelse return false;
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return false;
    const reset = log_dispatch.private_data and !private_data;
    logger.options.max_level = level;
    log_dispatch.private_data = private_data;
    log_dispatch.generation +%= 1;
    if (reset) {
        var threaded = std.Io.Threaded.init(std.heap.c_allocator, .{});
        defer threaded.deinit();
        logger.reset(threaded.io()) catch return false;
    }
    return true;
}

// The runtime schedules flushing off packet-processing threads and owns the file path.
fn partoutLogFlush(path: [*:0]const u8) callconv(.c) bool {
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return false;
    var threaded = std.Io.Threaded.init(std.heap.c_allocator, .{});
    defer threaded.deinit();
    logger.flushFile(threaded.io(), std.mem.span(path)) catch return false;
    return true;
}

fn partoutLogLive(since_ms: i64, max_level: c_int) callconv(.c) ?[*:0]u8 {
    mutex.lock();
    defer mutex.unlock();
    const level = std.enums.fromInt(Level, max_level) orelse return null;
    const logger = if (local_logger) |*value| value else return null;
    const now_ms = @as(i64, portable_c.pp_time_unix_seconds()) * 1000;
    const json = logger.liveJSON(std.heap.c_allocator, since_ms, level, now_ms) catch return null;
    return json.ptr;
}

comptime {
    @export(&partoutLogAppend, .{ .name = "partout_log_append" });
    @export(&partoutLogUpdate, .{ .name = "partout_log_update" });
    @export(&partoutLogFlush, .{ .name = "partout_log_flush" });
    @export(&partoutLogLive, .{ .name = "partout_log_live" });
}

// MARK: Dispatch to local storage and the runtime

fn currentLogLine(level: c_int, message: [:0]const u8) api.LogLine {
    return .{
        .context = currentContext(),
        .level = @fromBackingInt(@intCast(level)),
        .message = message,
        .timestamp_ms = @as(i64, portable_c.pp_time_unix_seconds()) * 1000,
    };
}

fn dispatchForLevel(level: c_int) ?LogDispatch {
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return null;
    if (level < 0 or level > @backingInt(logger.options.max_level)) return null;
    return log_dispatch;
}

// A dispatch is a snapshot of callback ownership and privacy.
// Callbacks run without the mutex.
const LogDispatch = struct {
    generation: u64 = 0,
    private_data: bool = false,
    callback: ?Callback = null,
    callback_ctx: ?*anyopaque = null,

    /// The borrowed message must have a trailing NUL for the C callback.
    fn emit(self: LogDispatch, record: api.LogLine) void {
        var formatted: ?[]u8 = null;
        defer if (formatted) |text| std.heap.c_allocator.free(text);
        {
            mutex.lock();
            defer mutex.unlock();
            // Do not persist records prepared under an earlier logging configuration.
            if (self.generation == log_dispatch.generation) {
                if (local_logger) |*logger| {
                    var text: ?[]const u8 = record.message;
                    if (!std.mem.eql(u8, logger.options.format, "%m")) {
                        formatted = logger.formatLine(std.heap.c_allocator, record) catch null;
                        text = formatted;
                    }
                    if (text) |value| _ = logger.appendFormatted(record, value) catch false;
                }
            }
        }

        // Host code can reenter logging. Storage failures must not suppress it.
        const callback = self.callback orelse return;
        var terminated_id: [uuid.string_length:0]u8 = @splat(0);
        var profile_id: ?[*:0]const u8 = null;
        var category: ?[:0]const u8 = null;
        defer if (category) |value| std.heap.c_allocator.free(value);
        if (record.context) |context| {
            if (context.category) |value| category = std.heap.c_allocator.dupeSentinel(u8, value, 0) catch return;
            if (context.profile_id) |id| {
                @memcpy(&terminated_id, &id);
                profile_id = &terminated_id;
            }
        }
        const context: partout_c.partout_log_context = .{
            .profile_id = profile_id,
            .category = if (category) |value| value.ptr else null,
        };
        const callback_context = if (profile_id != null or category != null) &context else null;
        const terminated = if (formatted) |text|
            std.heap.c_allocator.dupeSentinel(u8, text, 0) catch null
        else
            null;
        defer if (terminated) |text| std.heap.c_allocator.free(text);
        const message = if (terminated) |text| text.ptr else record.message.ptr[0..record.message.len :0].ptr;
        callback(self.callback_ctx, record.level.raw(), callback_context, message);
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
    history: std.ArrayList(api.LogLine) = .empty,
    history_bytes: usize = 0,
    path: ?[]u8 = null,
    file_offset: u64 = 0,

    const Format = struct {
        const archive = "{s}.{d}.{s}";
    };

    pub const Options = struct {
        format: []const u8 = "%m",
        max_level: Level = .info,
        max_pending_bytes: usize = 256 * 1024,
        max_file_bytes: u64 = 5 * 1024 * 1024,
        max_history_lines: usize = 1000,
        max_history_bytes: usize = 256 * 1024,
        /// Archive age by modification time; null preserves all archives.
        max_age_seconds: ?u64 = null,
    };

    pub fn init(allocator: std.mem.Allocator, options: Options) !LocalLogger {
        if (options.max_pending_bytes == 0 or options.max_file_bytes == 0 or
            options.max_history_lines == 0 or options.max_history_bytes == 0)
            return error.InvalidOptions;
        var owned_options = options;
        owned_options.format = try allocator.dupe(u8, options.format);
        return .{ .allocator = allocator, .options = owned_options };
    }

    /// Does not implicitly flush; flush before replacing the logger.
    pub fn deinit(self: *LocalLogger) void {
        self.allocator.free(self.options.format);
        for (self.pending.items) |text| self.allocator.free(text);
        self.pending.deinit(self.allocator);
        for (self.history.items) |line| line.deinit(self.allocator);
        self.history.deinit(self.allocator);
        if (self.path) |path| self.allocator.free(path);
        self.* = undefined;
    }

    /// Discards buffered records and truncates the active file, if known.
    /// A truncation failure is returned to the caller without retrying.
    pub fn reset(self: *LocalLogger, io: std.Io) !void {
        for (self.pending.items) |text| self.allocator.free(text);
        self.pending.clearRetainingCapacity();
        self.pending_bytes = 0;
        for (self.history.items) |line| line.deinit(self.allocator);
        self.history.clearRetainingCapacity();
        self.history_bytes = 0;
        const path = self.path orelse return;
        const file = try std.Io.Dir.cwd().createFile(io, path, .{ .truncate = true });
        defer file.close(io);
        self.file_offset = 0;
    }

    /// Copies accepted messages. Filtered levels return before validation/allocation.
    pub fn append(self: *LocalLogger, record: api.LogLine) !bool {
        if (record.level.raw() > @backingInt(self.options.max_level)) return false;
        if (!std.unicode.utf8ValidateSlice(record.message)) return error.InvalidMessage;
        const text = try self.formatLine(self.allocator, record);
        defer self.allocator.free(text);
        return self.appendFormatted(record, text);
    }

    fn appendFormatted(self: *LocalLogger, record: api.LogLine, formatted: []const u8) !bool {
        if (record.level.raw() > @backingInt(self.options.max_level)) return false;
        if (!std.unicode.utf8ValidateSlice(record.message)) return error.InvalidMessage;
        const text = try self.allocator.print("{s}\n", .{formatted});
        errdefer self.allocator.free(text);
        if (text.len > self.options.max_pending_bytes) return error.RecordTooLarge;
        // Live history continues even when persistence is backed up.
        if (historySize(record) <= self.options.max_history_bytes) {
            var line = record;
            line.message = try self.allocator.dupe(u8, record.message);
            errdefer self.allocator.free(line.message);
            if (line.context) |*context| {
                if (context.category) |category| context.category = try self.allocator.dupe(u8, category);
            }
            errdefer if (line.context) |context| context.deinit(self.allocator);
            try self.history.append(self.allocator, line);
            self.history_bytes += historySize(line);
            self.trimHistory(record.timestamp_ms);
        }
        if (text.len > self.options.max_pending_bytes - self.pending_bytes) {
            const path = self.path orelse return error.PendingFull;
            var threaded = std.Io.Threaded.init(self.allocator, .{});
            defer threaded.deinit();
            try self.flushFile(threaded.io(), path);
        }
        try self.pending.append(self.allocator, text);
        self.pending_bytes += text.len;
        return true;
    }

    fn formatLine(
        self: *const LocalLogger,
        allocator: std.mem.Allocator,
        line: api.LogLine,
    ) ![]u8 {
        var output: std.Io.Writer.Allocating = .init(allocator);
        defer output.deinit();
        const writer = &output.writer;
        var remaining = self.options.format;
        while (remaining.len > 0) {
            const token = if (remaining.len >= 2 and remaining[0] == '%') remaining[1] else 0;
            switch (token) {
                't' => {
                    var time: [9]u8 = undefined;
                    if (!portable_c.pp_time_local_hms(@divFloor(line.timestamp_ms, 1000), &time)) return error.InvalidTimestamp;
                    writer.writeAll(time[0..8]) catch return error.OutOfMemory;
                },
                'u' => writer.print("{d}", .{line.timestamp_ms}) catch return error.OutOfMemory,
                'l' => {
                    const level: Level = @fromBackingInt(@intCast(line.level.raw()));
                    writer.writeAll(@tagName(level)) catch return error.OutOfMemory;
                },
                'c' => {
                    const profile_id = if (line.context) |context| context.profile_id else null;
                    if (profile_id) |id| {
                        var prefix = id[0..8].*;
                        for (&prefix) |*ch| ch.* = std.ascii.toUpper(ch.*);
                        writer.print("[{s}]", .{prefix}) catch return error.OutOfMemory;
                    } else {
                        writer.writeAll("[GLOBAL]") catch return error.OutOfMemory;
                    }
                },
                'm' => writer.writeAll(line.message) catch return error.OutOfMemory,
                else => {
                    writer.writeByte(remaining[0]) catch return error.OutOfMemory;
                    remaining = remaining[1..];
                    continue;
                },
            }
            remaining = remaining[2..];
        }
        return output.toOwnedSlice();
    }

    fn historySize(line: api.LogLine) usize {
        var category_len: usize = 0;
        if (line.context) |context| {
            if (context.category) |category| category_len = category.len;
        }
        return line.message.len + category_len;
    }

    fn trimHistory(self: *LocalLogger, now_ms: i64) void {
        var kept: usize = 0;
        for (self.history.items) |line| {
            const expired = if (self.options.max_age_seconds) |age|
                @as(i128, line.timestamp_ms) < @as(i128, now_ms) - @as(i128, age) * 1000
            else
                false;
            if (expired) {
                self.history_bytes -= historySize(line);
                line.deinit(self.allocator);
            } else {
                self.history.items[kept] = line;
                kept += 1;
            }
        }
        self.history.items.len = kept;
        while (self.history.items.len > self.options.max_history_lines or self.history_bytes > self.options.max_history_bytes) {
            const line = self.history.orderedRemove(0);
            self.history_bytes -= historySize(line);
            line.deinit(self.allocator);
        }
    }

    /// Allocated JSON array of chronological records, independent of pending writes.
    pub fn liveJSON(self: *LocalLogger, allocator: std.mem.Allocator, since_ms: i64, max_level: Level, now_ms: i64) ![:0]u8 {
        self.trimHistory(now_ms);
        var lines: std.ArrayList(api.LogLine) = .empty;
        defer {
            for (lines.items) |line| allocator.free(line.message);
            lines.deinit(allocator);
        }
        for (self.history.items) |line| {
            if (line.timestamp_ms < since_ms or line.level.raw() > @backingInt(max_level)) continue;
            var output = line;
            output.message = try self.formatLine(allocator, line);
            errdefer allocator.free(output.message);
            try lines.append(allocator, output);
        }
        return util.encodeJsonValueZ(allocator, lines.items);
    }

    /// The file and its archives are exclusively owned by this logger. Successful
    /// records leave the queue; retries overwrite from the last acknowledged offset.
    /// This does not guarantee durability across process crashes or power loss.
    pub fn flushFile(self: *LocalLogger, io: std.Io, path: []const u8) !void {
        const dir = try std.Io.Dir.cwd().createDirPathOpen(io, std.fs.path.dirname(path) orelse ".", .{ .open_options = .{ .iterate = true } });
        defer dir.close(io);
        const filename = std.fs.path.basename(path);
        const same_path = if (self.path) |previous| std.mem.eql(u8, previous, path) else false;
        if (!same_path) {
            const owned_path = try self.allocator.dupe(u8, path);
            errdefer self.allocator.free(owned_path);
            const file = try dir.createFile(io, filename, .{ .truncate = false });
            defer file.close(io);
            const file_offset = try file.length(io);
            if (self.path) |previous| self.allocator.free(previous);
            self.path = owned_path;
            self.file_offset = file_offset;
        }
        // Diagnostics may delete or truncate the current file between flushes.
        const size = if (dir.statFile(io, filename, .{})) |stat| stat.size else |err| switch (err) {
            error.FileNotFound => 0,
            else => return err,
        };
        self.file_offset = @min(self.file_offset, size);
        defer self.pruneFiles(io, dir, filename) catch {};
        var written: usize = 0;
        defer {
            std.mem.copyForwards([]u8, self.pending.items, self.pending.items[written..]);
            self.pending.items.len -= written;
        }
        for (self.pending.items) |text| {
            // Oversized records stay intact in a file of their own.
            if (self.file_offset > 0 and (self.file_offset >= self.options.max_file_bytes or text.len > self.options.max_file_bytes - self.file_offset)) {
                const archive = try self.allocator.print(Format.archive, .{ filename, portable_c.pp_time_unix_seconds(), try uuid.newId() });
                defer self.allocator.free(archive);
                try dir.rename(filename, dir, archive, io);
                self.file_offset = 0;
            }
            const file = try dir.createFile(io, filename, .{ .truncate = false });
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

    fn isArchive(name: []const u8, filename: []const u8) bool {
        if (!std.mem.startsWith(u8, name, filename) or name.len <= filename.len or name[filename.len] != '.') return false;
        const suffix = name[filename.len + 1 ..];
        const separator = std.mem.indexOfScalar(u8, suffix, '.') orelse return false;
        _ = std.fmt.parseInt(i64, suffix[0..separator], 10) catch return false;
        return uuid.isValid(suffix[separator + 1 ..]);
    }

    fn pruneFiles(self: *LocalLogger, io: std.Io, dir: std.Io.Dir, filename: []const u8) !void {
        const max_age = self.options.max_age_seconds orelse return;
        const cutoff = std.Io.Clock.real.now(io).nanoseconds - @as(i96, max_age) * std.time.ns_per_s;
        var iterator = dir.iterate();
        while (try iterator.next(io)) |entry| {
            if (entry.kind != .file or !isArchive(entry.name, filename)) continue;
            const modified = (try dir.statFile(io, entry.name, .{})).mtime.nanoseconds;
            if (modified < cutoff) dir.deleteFile(io, entry.name) catch {};
        }
    }
};
