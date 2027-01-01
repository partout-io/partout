// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const builtin = @import("builtin");
const source = @import("source");

const ffi = source.ffi;
const portable_c = ffi.portable;

test "portable filesystem creates nested directories" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const nested = try allocator.printSentinel(
        ".zig-cache/tmp/{s}/first/second",
        .{tmp.sub_path},
        0,
    );
    defer allocator.free(nested);

    try std.testing.expect(portable_c.pp_file_create_directories(nested.ptr));
    const directory = try tmp.dir.openDir(std.testing.io, "first/second", .{});
    directory.close(std.testing.io);
    try std.testing.expect(portable_c.pp_file_create_directories(nested.ptr));
}

test "portable clock returns Unix time" {
    try std.testing.expect(portable_c.pp_time_unix_seconds() > 0);
}

test "portable filesystem handles parent components and file collisions" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    try tmp.dir.createDir(std.testing.io, "existing", .default_dir);
    const path = try allocator.printSentinel(
        ".zig-cache/tmp/{s}/existing/../new//nested/",
        .{tmp.sub_path},
        0,
    );
    defer allocator.free(path);
    try std.testing.expect(portable_c.pp_file_create_directories(path));
    const directory = try tmp.dir.openDir(std.testing.io, "new/nested", .{});
    directory.close(std.testing.io);
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "file", .data = "keep" });
    for ([_][]const u8{ "file", "file/child" }) |suffix| {
        const collision = try allocator.printSentinel(".zig-cache/tmp/{s}/{s}", .{ tmp.sub_path, suffix }, 0);
        defer allocator.free(collision);
        try std.testing.expect(!portable_c.pp_file_create_directories(collision));
    }
}

test "portable file read supports borrowed and joined paths" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const parent = try allocator.printSentinel(".zig-cache/tmp/{s}", .{tmp.sub_path}, 0);
    defer allocator.free(parent);
    for ([_][]const u8{ "", "one\x00two\n" }) |contents| {
        try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "input", .data = contents });
        const path = try allocator.printSentinel("{s}/input", .{parent}, 0);
        defer allocator.free(path);
        const direct = portable_c.pp_file_read(path, null) orelse return error.TestUnexpectedResult;
        defer portable_c.pp_free(direct);
        const joined = portable_c.pp_file_read("input", parent) orelse return error.TestUnexpectedResult;
        defer portable_c.pp_free(joined);
        try std.testing.expectEqualSlices(u8, contents, direct[0..contents.len]);
        try std.testing.expectEqualSlices(u8, contents, joined[0..contents.len]);
        try std.testing.expectEqual(@as(u8, 0), direct[contents.len]);
        try std.testing.expectEqual(@as(u8, 0), joined[contents.len]);
    }
    try std.testing.expect(portable_c.pp_file_read("missing", parent) == null);
}

test "portable file removal supports long Unicode paths" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const segment: [140]u8 = @splat('x');
    const directory = try allocator.printSentinel(
        ".zig-cache/tmp/{s}/{s}/{s}",
        .{ tmp.sub_path, segment, segment },
        0,
    );
    defer allocator.free(directory);
    try std.testing.expect(portable_c.pp_file_create_directories(directory));
    const path = try allocator.printSentinel("{s}/证书.pem", .{directory}, 0);
    defer allocator.free(path);
    const file = portable_c.pp_file_open(path, "wb") orelse return error.TestUnexpectedResult;
    try std.testing.expectEqual(@as(c_int, 0), portable_c.pp_file_close(file));
    _ = try std.Io.Dir.cwd().statFile(std.testing.io, path, .{});
    try std.testing.expectEqual(@as(c_int, 0), portable_c.pp_file_remove(path));
    try std.testing.expectError(error.FileNotFound, std.Io.Dir.cwd().statFile(std.testing.io, path, .{}));
    try std.testing.expect(portable_c.pp_file_remove(path) != 0);
    if (builtin.os.tag == .windows) try std.testing.expect(portable_c.pp_file_remove("\xff") != 0);
}

test "portable Windows paths support UNC and extended paths" {
    if (builtin.os.tag != .windows) return error.SkipZigTest;
    const cases = .{
        .{ "C:/first/../second", "\\\\?\\C:\\second" },
        .{ "//server/share/first/../second", "\\\\?\\UNC\\server\\share\\second" },
        .{ "\\\\?\\C:\\second", "\\\\?\\C:\\second" },
        .{ "\\\\?\\UNC\\server\\share\\second", "\\\\?\\UNC\\server\\share\\second" },
    };
    inline for (cases) |case| {
        const path = portable_c.pp_file_windows_path_create(case[0]) orelse return error.TestUnexpectedResult;
        defer portable_c.pp_file_windows_path_free(path);
        try std.testing.expectEqualSlices(u16, std.unicode.utf8ToUtf16LeStringLiteral(case[1]), std.mem.span(path));
    }
    try std.testing.expect(portable_c.pp_file_windows_path_create("\xff") == null);
}

test "portable log supports long relative Unicode paths" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const segment: [140]u8 = @splat('x');
    const path = try allocator.printSentinel(
        ".zig-cache/tmp/{s}/{s}/{s}/日志/current.log",
        .{ tmp.sub_path, segment, segment },
        0,
    );
    defer allocator.free(path);
    const directory = try allocator.dupeSentinel(u8, std.fs.path.dirname(path) orelse ".", 0);
    defer allocator.free(directory);
    const basename = try allocator.dupeSentinel(u8, std.fs.path.basename(path), 0);
    defer allocator.free(basename);
    var offset: u64 = 0;
    {
        const file = try openLog(path, &offset);
        defer _ = portable_c.pp_file_close(file);
        try std.testing.expect(portable_c.pp_log_append(file, "saved\n", 6));
    }
    const text = portable_c.pp_file_read(path, null) orelse return error.TestUnexpectedResult;
    defer portable_c.pp_free(text);
    try std.testing.expectEqualStrings("saved\n", std.mem.span(text));
    try std.testing.expect(portable_c.pp_log_rotate(basename, directory, "12345678-1234-4234-8234-123456789ABC"));
    try std.testing.expect(portable_c.pp_log_reset(basename, directory));
}

test "portable file append shares access with readers and writers" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "current.log", .data = "before\n" });
    const path = try allocator.printSentinel(".zig-cache/tmp/{s}/current.log", .{tmp.sub_path}, 0);
    defer allocator.free(path);
    const reader = portable_c.pp_file_open(path, "rb") orelse return error.TestUnexpectedResult;
    defer _ = portable_c.pp_file_close(reader);
    const writer = portable_c.pp_file_open(path, "ab") orelse return error.TestUnexpectedResult;
    defer _ = portable_c.pp_file_close(writer);
    const other_writer = portable_c.pp_file_open(path, "ab") orelse return error.TestUnexpectedResult;
    defer _ = portable_c.pp_file_close(other_writer);
    try std.testing.expect(portable_c.pp_log_append(writer, "after\n", 6));
    const contents = portable_c.pp_file_read(path, null) orelse return error.TestUnexpectedResult;
    defer portable_c.pp_free(contents);
    try std.testing.expectEqualStrings("before\nafter\n", std.mem.span(contents));
}

test "portable log appends to write-only files without truncating" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "current.log", .data = "before\nstale-tail" });
    const original = try tmp.dir.openFile(std.testing.io, "current.log", .{ .mode = .read_write });
    defer if (builtin.os.tag != .windows) original.close(std.testing.io);
    if (builtin.os.tag != .windows) {
        try original.setPermissions(std.testing.io, .fromMode(0o200));
    } else {
        original.close(std.testing.io);
    }
    defer if (builtin.os.tag != .windows) {
        original.setPermissions(std.testing.io, .fromMode(0o600)) catch {};
    };
    const path = try allocator.printSentinel(".zig-cache/tmp/{s}/current.log", .{tmp.sub_path}, 0);
    defer allocator.free(path);
    var offset: u64 = 0;
    {
        const file = try openLog(path, &offset);
        defer _ = portable_c.pp_file_close(file);
        try std.testing.expectEqual(@as(u64, 17), offset);
        try std.testing.expect(portable_c.pp_log_append(file, "new\n", 4));
    }
    if (builtin.os.tag != .windows) {
        try original.setPermissions(std.testing.io, .fromMode(0o600));
    }
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "current.log", allocator, .limited(100));
    defer allocator.free(contents);
    try std.testing.expectEqualStrings("before\nstale-tailnew\n", contents);
}

test "portable log appends records and resets" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const path = try allocator.printSentinel(".zig-cache/tmp/{s}/日志/nested/current.log", .{tmp.sub_path}, 0);
    defer allocator.free(path);
    const directory = try allocator.dupeSentinel(u8, std.fs.path.dirname(path) orelse ".", 0);
    defer allocator.free(directory);
    const basename = try allocator.dupeSentinel(u8, std.fs.path.basename(path), 0);
    defer allocator.free(basename);
    var offset: u64 = 0;
    {
        const file = try openLog(path, &offset);
        defer _ = portable_c.pp_file_close(file);
        try std.testing.expectEqual(@as(u64, 0), offset);
        try std.testing.expect(portable_c.pp_log_append(file, "one\n", 4));
        // Existing bytes, including partial records, are preserved.
        try std.testing.expectEqual(@as(usize, 10), portable_c.pp_file_write(file, "stale-tail", 10));
        try std.testing.expect(portable_c.pp_log_append(file, "two\n", 4));
    }
    const text = portable_c.pp_file_read(path, null) orelse return error.TestUnexpectedResult;
    defer portable_c.pp_free(text);
    try std.testing.expectEqualStrings("one\nstale-tailtwo\n", std.mem.span(text));
    {
        const read_only = portable_c.pp_file_open(path, "rb") orelse return error.TestUnexpectedResult;
        defer _ = portable_c.pp_file_close(read_only);
        try std.testing.expect(!portable_c.pp_log_append(read_only, "fail", 4));
    }
    {
        const file = try openLog(path, &offset);
        defer _ = portable_c.pp_file_close(file);
        try std.testing.expectEqual(@as(u64, 18), offset);
    }
    try std.testing.expect(portable_c.pp_log_reset(basename, directory));
    const empty = portable_c.pp_file_read(path, null) orelse return error.TestUnexpectedResult;
    defer portable_c.pp_free(empty);
    try std.testing.expectEqualStrings("", std.mem.span(empty));
}

test "portable log rotation and retention preserve unrelated files" {
    const allocator = std.testing.allocator;
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try allocator.printSentinel(".zig-cache/tmp/{s}/tunnel.log", .{tmp.sub_path}, 0);
    defer allocator.free(path);
    const directory = try allocator.dupeSentinel(u8, std.fs.path.dirname(path) orelse ".", 0);
    defer allocator.free(directory);
    const basename = try allocator.dupeSentinel(u8, std.fs.path.basename(path), 0);
    defer allocator.free(basename);
    var offset: u64 = 0;
    {
        const file = try openLog(path, &offset);
        try std.testing.expect(portable_c.pp_log_append(file, "saved\n", 6));
        try std.testing.expectEqual(@as(c_int, 0), portable_c.pp_file_close(file));
    }
    const archive_id = "12345678-1234-4234-8234-123456789ABC";
    try std.testing.expect(portable_c.pp_log_rotate(basename, directory, archive_id));
    try std.testing.expectError(error.FileNotFound, tmp.dir.statFile(std.testing.io, "tunnel.log", .{}));
    var iterator = tmp.dir.iterate();
    const entry = (try iterator.next(std.testing.io)) orelse return error.TestUnexpectedResult;
    const archive = try allocator.dupe(u8, entry.name);
    defer allocator.free(archive);
    try std.testing.expect(std.mem.startsWith(u8, archive, "tunnel.log."));
    const separator = std.mem.lastIndexOfScalar(u8, archive, '.') orelse return error.TestUnexpectedResult;
    try std.testing.expectEqualStrings(archive_id[0..8], archive[separator + 1 ..]);
    {
        const old = try tmp.dir.openFile(std.testing.io, archive, .{ .mode = .read_write });
        defer old.close(std.testing.io);
        try old.setTimestamps(std.testing.io, .{ .modify_timestamp = .{ .new = .{ .nanoseconds = 0 } } });
    }
    try std.testing.expect(portable_c.pp_log_reset(basename, directory));
    const unrelated = "other.log.1.12345678-1234-4234-8234-123456789ABC";
    const malformed = "tunnel.log.not-a-timestamp.suffix";
    const arbitrary_suffix = "tunnel.log.1.not-a-uuid";
    const empty_suffix = "tunnel.log.1.";
    const recent = "tunnel.log.1.12345678-1234-4234-8234-123456789ABC";
    for ([_][]const u8{ unrelated, malformed, arbitrary_suffix, empty_suffix, recent }) |name| {
        try tmp.dir.writeFile(std.testing.io, .{ .sub_path = name, .data = "keep" });
    }
    for ([_][]const u8{ unrelated, malformed, arbitrary_suffix, empty_suffix }) |name| {
        const old = try tmp.dir.openFile(std.testing.io, name, .{ .mode = .read_write });
        defer old.close(std.testing.io);
        try old.setTimestamps(std.testing.io, .{ .modify_timestamp = .{ .new = .{ .nanoseconds = 0 } } });
    }
    const archive_directory = "tunnel.log.1.12345678-1234-4234-8234-123456789ABD";
    try tmp.dir.createDir(std.testing.io, archive_directory, .default_dir);
    portable_c.pp_log_prune(basename, directory, 0);
    _ = try tmp.dir.statFile(std.testing.io, archive, .{});
    portable_c.pp_log_prune(basename, directory, std.math.maxInt(u64));
    _ = try tmp.dir.statFile(std.testing.io, archive, .{});
    portable_c.pp_log_prune(basename, directory, 3600);
    try std.testing.expectError(error.FileNotFound, tmp.dir.statFile(std.testing.io, archive, .{}));
    try std.testing.expectError(error.FileNotFound, tmp.dir.statFile(std.testing.io, arbitrary_suffix, .{}));
    for ([_][]const u8{ unrelated, malformed, empty_suffix, recent, archive_directory, "tunnel.log" }) |name| {
        _ = try tmp.dir.statFile(std.testing.io, name, .{});
    }
}

fn openLog(path: [:0]const u8, size: *u64) !*portable_c.FILE {
    const directory = try std.testing.allocator.dupeSentinel(u8, std.fs.path.dirname(path) orelse ".", 0);
    defer std.testing.allocator.free(directory);
    const basename = try std.testing.allocator.dupeSentinel(u8, std.fs.path.basename(path), 0);
    defer std.testing.allocator.free(basename);
    return portable_c.pp_log_open(basename, directory, size) orelse error.TestUnexpectedResult;
}
