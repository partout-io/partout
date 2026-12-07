// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");

const api = @import("api.zig");
const concurrency = @import("concurrency.zig");
const portable_c = @import("portable_c");
const privacy = @import("logging_privacy.zig");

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

var mutex: concurrency.Mutex = .{};
var logs_private_data: bool = false;
var max_level: Level = .debug;
var external_logger_ctx: ?*anyopaque = null;
var external_logger: ?Callback = null;
var local_logger: ?LocalLogger = null;
var generation: u64 = 0;

/// C ABI entry point used by foreign callers to forward a log message.
fn partoutLog(
    level: c_int,
    message: [*:0]const u8,
) callconv(.c) void {
    const target = loggerForLevel(level) orelse return;
    target.writeCurrent(level, message);
}

// The runtime schedules flushing off packet-processing threads and owns the path.
fn partoutLogFlush(directory: [*:0]const u8) callconv(.c) bool {
    mutex.lock();
    defer mutex.unlock();
    const logger = if (local_logger) |*value| value else return false;
    if (logger.pending_bytes == 0) return true;
    var threaded = std.Io.Threaded.init(std.heap.c_allocator, .{});
    defer threaded.deinit();
    const io = threaded.io();
    const dir = std.Io.Dir.cwd().createDirPathOpen(io, std.mem.span(directory), .{ .open_options = .{ .iterate = true } }) catch return false;
    defer dir.close(io);
    var store = FileStore.init(dir, io, 5 * 1024 * 1024, 3) catch return false;
    logger.flush(store.sink()) catch return false;
    return true;
}

comptime {
    @export(&partoutLog, .{ .name = "partout_log" });
    @export(&partoutLogFlush, .{ .name = "partout_log_flush" });
}

/// Configures global logging state.
///
/// `private_data` records whether callers permit sensitive values in logs.
/// The optional callback receives the same processed text as local storage.
/// Flush before reinitializing; initialization replaces the local queues.
pub fn init(
    level: Level,
    private_data: bool,
    logger: ?Callback,
    logger_ctx: ?*anyopaque,
) void {
    mutex.lock();
    if (local_logger) |*previous| previous.deinit();
    local_logger = LocalLogger.init(std.heap.c_allocator, .{ .max_level = level }) catch unreachable;
    generation +%= 1;
    max_level = level;
    logs_private_data = private_data;
    external_logger = logger;
    external_logger_ctx = logger_ctx;
    mutex.unlock();

    write(.notice, "Partout initialized");
}

/// Resets global logging state to its disabled defaults.
pub fn deinit() void {
    mutex.lock();
    defer mutex.unlock();
    if (local_logger) |*logger| logger.deinit();
    local_logger = null;
    generation +%= 1;
    logs_private_data = false;
    max_level = .debug;
    external_logger_ctx = null;
    external_logger = null;
}

/// Reports whether logging sensitive values is currently allowed.
pub fn logsPrivateData() bool {
    mutex.lock();
    defer mutex.unlock();
    return logs_private_data;
}

/// Reports whether logging is initialized.
pub fn hasLogger() bool {
    mutex.lock();
    defer mutex.unlock();
    return local_logger != null;
}

pub const sensitive = privacy.sensitive;
pub const redacted_value = privacy.redacted_value;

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
    const target = loggerForLevel(@backingInt(level)) orelse return;
    var arena = std.heap.ArenaAllocator.init(std.heap.c_allocator);
    defer arena.deinit();
    const allocator = arena.allocator();
    const prepared = privacy.prepareArguments(
        allocator,
        args,
        target.private_data,
    ) catch return;
    const message = allocator.printSentinel(fmt, prepared, 0) catch return;
    target.writeCurrent(@backingInt(level), message.ptr);
}

/// Forwards a borrowed C string directly to the configured C logger.
pub fn writeCString(level: Level, message: [*:0]const u8) void {
    partoutLog(@backingInt(level), message);
}

/// Forwards borrowed strings with explicit identity, without changing thread context.
/// A null profile ID denotes a global record. Strings live through the callback.
pub fn writeCStringWithProfile(profile_id: ?[*:0]const u8, level: Level, message: [*:0]const u8) void {
    const target = loggerForLevel(@backingInt(level)) orelse return;
    target.write(profile_id, @backingInt(level), message);
}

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
            .DNS => |*value| writeProfileModule(level, prefix, "DNSModule", value),
            .HTTPProxy => |*value| writeProfileModule(level, prefix, "HTTPProxyModule", value),
            .IP => |*value| writeProfileModule(level, prefix, "IPModule", value),
            .OnDemand => |*value| writeProfileModule(level, prefix, "OnDemandModule", value),
            .OpenVPN => |*value| writeProfileModule(level, prefix, "OpenVPNModule", value),
            .WireGuard => |*value| writeProfileModule(level, prefix, "WireGuardModule", value),
        }
    }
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

// Snapshot callback ownership and privacy together, then release the lock before
// formatting or invoking host code.
const LogTarget = struct {
    logger: ?Callback,
    generation: u64,
    logger_ctx: ?*anyopaque,
    private_data: bool,

    fn write(self: LogTarget, profile_id: ?[*:0]const u8, level: c_int, message: [*:0]const u8) void {
        store: {
            mutex.lock();
            defer mutex.unlock();
            // Formatting may reinitialize logging; do not enqueue stale private text.
            if (self.generation != generation) break :store;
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
        if (self.logger) |callback| callback(self.logger_ctx, profile_id, level, message);
    }

    fn writeCurrent(self: LogTarget, level: c_int, message: [*:0]const u8) void {
        const context = current_context;
        const profile_id: ?[*:0]const u8 = if (context.profile_id) |*id| id else null;
        self.write(profile_id, level, message);
    }
};

fn loggerForLevel(level: c_int) ?LogTarget {
    mutex.lock();
    defer mutex.unlock();
    if (level < 0 or level > @backingInt(max_level) or local_logger == null) return null;
    return .{ .logger = external_logger, .logger_ctx = external_logger_ctx, .private_data = logs_private_data, .generation = generation };
}

fn writeProfileModule(
    level: Level,
    prefix: [:0]const u8,
    comptime name: [:0]const u8,
    value: anytype,
) void {
    writef(level, "\t\t{s} " ++ name ++ ": {s}", .{ prefix, value });
}

/// Writes a duration in seconds using a compact `h`, `m`, and `s`
/// representation.
pub fn logTimeSeconds(
    level: Level,
    comptime prefix: []const u8,
    seconds: f64,
) void {
    const ticks: u64 = if (seconds > 0) @intFromFloat(seconds) else 0;
    logTimeTicks(level, prefix, ticks);
}

/// Writes a duration in milliseconds using a compact `h`, `m`, and `s`
/// representation.
pub fn logTimeMs(
    level: Level,
    comptime prefix: []const u8,
    milliseconds: u64,
) void {
    logTimeTicks(level, prefix, milliseconds / 1000);
}

fn logTimeTicks(
    level: Level,
    comptime prefix: []const u8,
    ticks: u64,
) void {
    const hours = ticks / 3600;
    const minutes = (ticks % 3600) / 60;
    const seconds = ticks % 60;
    if (hours > 0 and minutes > 0 and seconds > 0) {
        writef(level, prefix ++ "{d}h{d}m{d}s", .{ hours, minutes, seconds });
    } else if (hours > 0 and minutes > 0) {
        writef(level, prefix ++ "{d}h{d}m", .{ hours, minutes });
    } else if (hours > 0 and seconds > 0) {
        writef(level, prefix ++ "{d}h{d}s", .{ hours, seconds });
    } else if (minutes > 0 and seconds > 0) {
        writef(level, prefix ++ "{d}m{d}s", .{ minutes, seconds });
    } else if (hours > 0) {
        writef(level, prefix ++ "{d}h", .{hours});
    } else if (minutes > 0) {
        writef(level, prefix ++ "{d}m", .{minutes});
    } else {
        writef(level, prefix ++ "{d}s", .{seconds});
    }
}

//#region Local logger

pub const Options = struct {
    max_level: Level = .info,
    max_history_bytes: usize = 256 * 1024,
    max_pending_bytes: usize = 256 * 1024,
};

/// Borrowed input; append copies the message and connection identity.
/// timestamp_ms is Unix time supplied by the caller, also making tests deterministic.
pub const Record = struct {
    timestamp_ms: i64,
    level: Level,
    context: Context = .{},
    message: []const u8,
};

/// Storage acknowledges complete records only. On failure it must be safe to
/// retry the same bytes. This permits filesystem and fault-injecting test sinks.
pub const Sink = struct {
    context: *anyopaque,
    write: *const fn (*anyopaque, []const u8) anyerror!void,
};

/// Independent storage: callers redact input, serialize access, and schedule
/// flushing away from packet processing. No global callback is installed here.
pub const LocalLogger = struct {
    allocator: std.mem.Allocator,
    options: Options,
    history: std.ArrayList(Entry) = .empty,
    pending: std.ArrayList(Entry) = .empty,
    history_bytes: usize = 0,
    pending_bytes: usize = 0,

    const Entry = struct { level: Level, text: []const u8 };

    pub fn init(allocator: std.mem.Allocator, options: Options) !LocalLogger {
        if (options.max_history_bytes == 0 or options.max_pending_bytes == 0)
            return error.InvalidOptions;
        return .{ .allocator = allocator, .options = options };
    }

    /// Does not implicitly flush: callers must handle persistence errors first.
    pub fn deinit(self: *LocalLogger) void {
        for (self.history.items) |entry| self.allocator.free(entry.text);
        for (self.pending.items) |entry| self.allocator.free(entry.text);
        self.history.deinit(self.allocator);
        self.pending.deinit(self.allocator);
        self.* = undefined;
    }

    /// Returns false for filtered severity. Capacity failures are explicit and
    /// leave both queues unchanged; pending messages are never silently dropped.
    /// Input must be UTF-8 with LF line endings and already privacy-filtered.
    pub fn append(self: *LocalLogger, record: Record) !bool {
        if (@backingInt(record.level) > @backingInt(self.options.max_level)) return false;
        if (!std.unicode.utf8ValidateSlice(record.message) or
            std.mem.indexOfScalar(u8, record.message, '\r') != null)
            return error.InvalidMessage;
        const profile: []const u8 = if (record.context.profile_id) |*id| id[0..36] else "GLOBAL";
        const text = try self.allocator.print("{d} [{s}] [{s}] {s}\n", .{
            record.timestamp_ms, @tagName(record.level), profile, record.message,
        });
        errdefer self.allocator.free(text);
        if (text.len > self.options.max_history_bytes or text.len > self.options.max_pending_bytes)
            return error.RecordTooLarge;
        if (text.len > self.options.max_pending_bytes - self.pending_bytes)
            return error.PendingFull;
        const copy = try self.allocator.dupe(u8, text);
        errdefer self.allocator.free(copy);
        try self.history.ensureUnusedCapacity(self.allocator, 1);
        try self.pending.ensureUnusedCapacity(self.allocator, 1);
        while (self.history_bytes > self.options.max_history_bytes - text.len) {
            const old = self.history.orderedRemove(0);
            self.history_bytes -= old.text.len;
            self.allocator.free(old.text);
        }
        self.history.appendAssumeCapacity(.{ .level = record.level, .text = text });
        self.pending.appendAssumeCapacity(.{ .level = record.level, .text = copy });
        self.history_bytes += text.len;
        self.pending_bytes += text.len;
        return true;
    }

    /// Lowering verbosity removes disallowed records from both memory queues.
    /// Already persisted records are unaffected; raising it cannot recover drops.
    pub fn setMaxLevel(self: *LocalLogger, level: Level) void {
        self.options.max_level = level;
        self.filter(&self.history, &self.history_bytes, level);
        self.filter(&self.pending, &self.pending_bytes, level);
    }

    fn filter(self: *LocalLogger, entries: *std.ArrayList(Entry), bytes: *usize, level: Level) void {
        var index: usize = 0;
        while (index < entries.items.len) {
            if (@backingInt(entries.items[index].level) <= @backingInt(level)) {
                index += 1;
                continue;
            }
            const entry = entries.orderedRemove(index);
            bytes.* -= entry.text.len;
            self.allocator.free(entry.text);
        }
    }

    /// Caller owns the returned UTF-8 text. Flush and rotation never clear history.
    pub fn snapshot(self: *const LocalLogger, allocator: std.mem.Allocator) ![]u8 {
        const result = try allocator.alloc(u8, self.history_bytes);
        var offset: usize = 0;
        for (self.history.items) |entry| {
            @memcpy(result[offset..][0..entry.text.len], entry.text);
            offset += entry.text.len;
        }
        return result;
    }

    /// Successful records are removed immediately; a failed record and all
    /// subsequent records remain pending. This is not a power-loss durability API.
    pub fn flush(self: *LocalLogger, sink: Sink) !void {
        while (self.pending.items.len > 0) {
            const entry = self.pending.items[0];
            try sink.write(sink.context, entry.text);
            _ = self.pending.orderedRemove(0);
            self.pending_bytes -= entry.text.len;
            self.allocator.free(entry.text);
        }
    }
};

/// Files named partout-<sequence>.log in a dedicated directory. Retention is
/// bounded by file count (including current), not wall-clock age. Restart opens
/// the highest sequence. Unrelated files are untouched. Directory and Io are
/// borrowed and must outlive the store; directory needs iteration permission.
pub const FileStore = struct {
    dir: std.Io.Dir,
    io: std.Io,
    max_file_bytes: u64,
    max_files: u64,
    sequence: u64 = 0,
    offset: u64 = 0,

    pub fn init(dir: std.Io.Dir, io: std.Io, max_file_bytes: u64, max_files: u64) !FileStore {
        if (max_file_bytes == 0 or max_files == 0) return error.InvalidOptions;
        var self = FileStore{ .dir = dir, .io = io, .max_file_bytes = max_file_bytes, .max_files = max_files };
        var iterator = dir.iterate();
        while (try iterator.next(io)) |entry| {
            if (entry.kind != .file) continue;
            if (parseSequence(entry.name)) |sequence| self.sequence = @max(self.sequence, sequence);
        }
        var buffer: [64]u8 = undefined;
        const name = try self.filename(&buffer);
        const file = try dir.createFile(io, name, .{ .truncate = false });
        defer file.close(io);
        self.offset = try file.length(io);
        try self.prune();
        return self;
    }

    pub fn sink(self: *FileStore) Sink {
        return .{ .context = self, .write = FileStore.write };
    }

    fn filename(self: *const FileStore, buffer: []u8) ![]const u8 {
        return std.fmt.bufPrint(buffer, "partout-{d}.log", .{self.sequence});
    }

    fn parseSequence(name: []const u8) ?u64 {
        if (!std.mem.startsWith(u8, name, "partout-") or !std.mem.endsWith(u8, name, ".log")) return null;
        const digits = name[8 .. name.len - 4];
        if (digits.len == 0 or (digits.len > 1 and digits[0] == '0')) return null;
        for (digits) |digit| if (digit < '0' or digit > '9') return null;
        return std.fmt.parseInt(u64, digits, 10) catch null;
    }

    fn prune(self: *FileStore) !void {
        var iterator = self.dir.iterate();
        while (try iterator.next(self.io)) |entry| {
            if (entry.kind != .file) continue;
            const sequence = parseSequence(entry.name) orelse continue;
            if (sequence < self.sequence and self.sequence - sequence >= self.max_files)
                try self.dir.deleteFile(self.io, entry.name);
        }
    }

    fn write(context: *anyopaque, bytes: []const u8) !void {
        const self: *FileStore = @ptrCast(@alignCast(context));
        // Oversized records stay intact in a file of their own.
        if (self.offset > 0 and (self.offset >= self.max_file_bytes or bytes.len > self.max_file_bytes - self.offset)) {
            self.sequence = try std.math.add(u64, self.sequence, 1);
            self.offset = 0;
        }
        try self.prune();
        var buffer: [64]u8 = undefined;
        const file = try self.dir.createFile(self.io, try self.filename(&buffer), .{ .truncate = false });
        defer file.close(self.io);
        // Retry overwrites any partial write at the last acknowledged offset.
        try file.writePositionalAll(self.io, bytes, self.offset);
        const end = try std.math.add(u64, self.offset, bytes.len);
        try file.setLength(self.io, end);
        self.offset = end;
    }
};

//#endregion
