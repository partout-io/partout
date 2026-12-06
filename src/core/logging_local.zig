// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

//! Independent, process-local log storage. No global callback is installed.
//! Callers redact messages before append, serialize access, and schedule flush
//! away from packet processing. A directory must have exactly one writer.
const std = @import("std");
const logging = @import("logging.zig");

pub const Options = struct {
    max_level: logging.Level = .info,
    max_history_bytes: usize = 256 * 1024,
    max_pending_bytes: usize = 256 * 1024,
};

/// Borrowed input; append copies the message and connection identity.
/// timestamp_ms is Unix time supplied by the caller, also making tests deterministic.
pub const Record = struct {
    timestamp_ms: i64,
    level: logging.Level,
    context: logging.Context = .{},
    message: []const u8,
};

/// Storage acknowledges complete records only. On failure it must be safe to
/// retry the same bytes. This permits filesystem and fault-injecting test sinks.
pub const Sink = struct {
    context: *anyopaque,
    write: *const fn (*anyopaque, []const u8) anyerror!void,
};

pub const LocalLogger = struct {
    allocator: std.mem.Allocator,
    options: Options,
    history: std.ArrayList(Entry) = .empty,
    pending: std.ArrayList(Entry) = .empty,
    history_bytes: usize = 0,
    pending_bytes: usize = 0,

    const Entry = struct { level: logging.Level, text: []const u8 };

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
    pub fn setMaxLevel(self: *LocalLogger, level: logging.Level) void {
        self.options.max_level = level;
        self.filter(&self.history, &self.history_bytes, level);
        self.filter(&self.pending, &self.pending_bytes, level);
    }

    fn filter(self: *LocalLogger, entries: *std.ArrayList(Entry), bytes: *usize, level: logging.Level) void {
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
        return .{ .context = self, .write = write };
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
