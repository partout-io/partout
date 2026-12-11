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
