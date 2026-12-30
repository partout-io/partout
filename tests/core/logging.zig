// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");
const partout_c = @import("partout_c");
const portable_c = @import("portable_c");

const api = @import("source").core_api;
const logging = @import("source").core_logging;

fn logOptions(overrides: anytype) api.LogOptions {
    var options = logging.default_options;
    inline for (@typeInfo(@TypeOf(overrides)).@"struct".field_names) |name| {
        @field(options, name) = @field(overrides, name);
    }
    return options;
}

const CapturingLogger = struct {
    var message: [256]u8 = undefined;
    var message_len: usize = 0;
    var profile_id: ?[36]u8 = null;

    fn reset() void {
        message_len = 0;
        profile_id = null;
    }

    fn log(_: ?*anyopaque, _: c_int, context: ?*const partout_c.partout_log_context, raw_message: [*:0]const u8) callconv(.c) void {
        const raw_profile_id = if (context) |value| value.profile_id else null;
        profile_id = if (raw_profile_id) |id| id[0..36].* else null;
        const value = std.mem.span(raw_message);
        message_len = @min(value.len, message.len);
        @memcpy(message[0..message_len], value[0..message_len]);
    }

    fn lastMessage() []const u8 {
        return message[0..message_len];
    }
};

const ReplacementLogger = struct {
    var saw_initialization = false;
    var saw_secret = false;

    fn reset() void {
        saw_initialization = false;
        saw_secret = false;
    }

    fn log(_: ?*anyopaque, _: c_int, _: ?*const partout_c.partout_log_context, raw_message: [*:0]const u8) callconv(.c) void {
        const message = std.mem.span(raw_message);
        saw_initialization = saw_initialization or std.mem.eql(
            u8,
            message,
            "Partout initialized",
        );
        saw_secret = saw_secret or std.mem.eql(u8, message, "secret");
    }
};

const ProfileLogger = struct {
    var saw_id = false;
    var saw_name = false;
    var saw_header = false;
    var saw_inactive_wireguard = false;
    var saw_active_on_demand = false;

    fn reset() void {
        saw_id = false;
        saw_name = false;
        saw_header = false;
        saw_inactive_wireguard = false;
        saw_active_on_demand = false;
    }

    fn log(_: ?*anyopaque, _: c_int, _: ?*const partout_c.partout_log_context, raw_message: [*:0]const u8) callconv(.c) void {
        const message = std.mem.span(raw_message);
        saw_id = saw_id or std.mem.eql(
            u8,
            message,
            "\tID: 00000000-0000-0000-0000-000000000000",
        );
        saw_name = saw_name or std.mem.eql(u8, message, "\tName: Test profile");
        saw_header = saw_header or std.mem.eql(u8, message, "\tModules:");
        saw_inactive_wireguard = saw_inactive_wireguard or std.mem.eql(
            u8,
            message,
            "\t\t- WireGuardModule: WireGuardModule(id=11111111-1111-4111-8111-111111111111)",
        );
        saw_active_on_demand = saw_active_on_demand or std.mem.eql(
            u8,
            message,
            "\t\t+ OnDemandModule: OnDemandModule(id=22222222-2222-4222-8222-222222222222)",
        );
    }
};

const ReconfiguringValue = struct {
    pub fn logging_formatter(
        allocator: std.mem.Allocator,
        _: ReconfiguringValue,
    ) ![]const u8 {
        logging.init(logging.default_options, false, ReplacementLogger.log, null);
        return allocator.dupe(u8, "secret");
    }
};

test "private data flag round-trips" {
    logging.init(logging.default_options, true, null, null);
    defer logging.deinit();
    try std.testing.expect(logging.logsPrivateData());
}

test "external logger callback receives caller state and profile identity separately" {
    const TestLogger = struct {
        var called = false;
        var saw_level = false;
        var saw_message = false;
        var saw_profile = false;

        fn log(ctx: ?*anyopaque, level: c_int, context: ?*const partout_c.partout_log_context, message: [*:0]const u8) callconv(.c) void {
            called = true;
            const profile_id = if (context) |value| value.profile_id else null;
            saw_profile = if (profile_id) |id| std.mem.eql(u8, std.mem.span(id), "abcdef12-1111-1111-1111-111111111111") else false;
            const saw_context: *bool = @ptrCast(@alignCast(ctx.?));
            saw_context.* = true;
            saw_level = level == @backingInt(logging.Level.notice);
            saw_message = std.mem.eql(u8, std.mem.span(message), "hello");
        }
    };

    var saw_context = false;
    logging.init(logging.default_options, false, TestLogger.log, &saw_context);
    defer logging.deinit();

    const scope = logging.enter("abcdef12-1111-1111-1111-111111111111".*);
    defer scope.leave();
    logging.write(.notice, "hello");

    try std.testing.expect(TestLogger.called);
    try std.testing.expect(saw_context);
    try std.testing.expect(TestLogger.saw_level);
    try std.testing.expect(TestLogger.saw_message);
    try std.testing.expect(TestLogger.saw_profile);
}

test "profile modules log active and inactive prefixes" {
    ProfileLogger.reset();
    logging.init(logging.default_options, false, ProfileLogger.log, null);
    defer logging.deinit();

    const wireguard_id = api.UUID{
        '1', '1', '1', '1', '1', '1', '1', '1', '-',
        '1', '1', '1', '1', '-', '4', '1', '1', '1',
        '-', '8', '1', '1', '1', '-', '1', '1', '1',
        '1', '1', '1', '1', '1', '1', '1', '1', '1',
    };
    const on_demand_id = api.UUID{
        '2', '2', '2', '2', '2', '2', '2', '2', '-',
        '2', '2', '2', '2', '-', '4', '2', '2', '2',
        '-', '8', '2', '2', '2', '-', '2', '2', '2',
        '2', '2', '2', '2', '2', '2', '2', '2', '2',
    };
    const modules = [_]api.TaggedModule{
        .{ .WireGuard = .{ .id = wireguard_id } },
        .{ .OnDemand = .{ .id = on_demand_id, .policy = .any } },
    };
    const active_modules_ids = [_]api.UUID{on_demand_id};
    const profile = api.Profile{
        .name = "Test profile",
        .modules = &modules,
        .active_modules_ids = &active_modules_ids,
    };

    logging.writeProfile(.notice, &profile);

    try std.testing.expect(ProfileLogger.saw_id);
    try std.testing.expect(ProfileLogger.saw_name);
    try std.testing.expect(ProfileLogger.saw_header);
    try std.testing.expect(ProfileLogger.saw_inactive_wireguard);
    try std.testing.expect(ProfileLogger.saw_active_on_demand);
}

test "default format forwards sentinel and C messages unchanged" {
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    defer logging.deinit();
    logging.write(.notice, "sentinel message");
    try std.testing.expectEqualStrings("sentinel message", CapturingLogger.lastMessage());
    logging.writeCString(.notice, "C message");
    try std.testing.expectEqualStrings("C message", CapturingLogger.lastMessage());
}

test "duration helpers log compact time representations" {
    CapturingLogger.reset();
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    defer logging.deinit();

    logging.logTimeSeconds(.debug, "Elapsed: ", 3661);
    try std.testing.expectEqualStrings(
        "Elapsed: 1h1m1s",
        CapturingLogger.lastMessage(),
    );

    logging.logTimeMs(.debug, "Delay: ", 120_000);
    try std.testing.expectEqualStrings(
        "Delay: 2m",
        CapturingLogger.lastMessage(),
    );
}

test "writef automatically redacts registered argument types" {
    CapturingLogger.reset();
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    defer logging.deinit();

    const endpoint = api.Endpoint{
        .address = "example.com",
        .port = 443,
    };
    logging.writef(.notice, "Public: {d}, endpoint: {s}", .{
        42,
        endpoint,
    });
    try std.testing.expectEqualStrings(
        "Public: 42, endpoint: <redacted>",
        CapturingLogger.lastMessage(),
    );

    const address = api.Address.parseRaw("192.0.2.1").?;
    logging.writef(.debug, "DNS64: mapped {s} to itself.", .{address});
    try std.testing.expectEqualStrings(
        "DNS64: mapped <redacted> to itself.",
        CapturingLogger.lastMessage(),
    );

    logging.writef(.debug, "DNS resolved {s}", .{
        logging.sensitive("example.com"),
    });
    try std.testing.expectEqualStrings(
        "DNS resolved <redacted>",
        CapturingLogger.lastMessage(),
    );

    logging.writef(.debug, "Sensitive number: {s}", .{
        logging.sensitive(@as(u16, 42)),
    });
    try std.testing.expectEqualStrings(
        "Sensitive number: <redacted>",
        CapturingLogger.lastMessage(),
    );

    logging.init(logging.default_options, true, CapturingLogger.log, null);
    logging.writef(.notice, "Public: {d}, endpoint: {s}", .{
        42,
        endpoint,
    });
    try std.testing.expectEqualStrings(
        "Public: 42, endpoint: example.com:443",
        CapturingLogger.lastMessage(),
    );

    logging.writef(.debug, "DNS resolved {s}", .{
        logging.sensitive("example.com"),
    });
    try std.testing.expectEqualStrings(
        "DNS resolved example.com",
        CapturingLogger.lastMessage(),
    );

    logging.writef(.debug, "Sensitive number: {s}", .{
        logging.sensitive(@as(u16, 42)),
    });
    try std.testing.expectEqualStrings(
        "Sensitive number: 42",
        CapturingLogger.lastMessage(),
    );
}

test "sensitive values use the policy captured by writef" {
    CapturingLogger.reset();
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    defer logging.deinit();

    const marked_while_private = logging.sensitive("example.com");
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    logging.writef(.debug, "DNS resolved {s}", .{marked_while_private});
    try std.testing.expectEqualStrings(
        "DNS resolved <redacted>",
        CapturingLogger.lastMessage(),
    );

    const marked_while_redacted = logging.sensitive("example.com");
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    logging.writef(.debug, "DNS resolved {s}", .{marked_while_redacted});
    try std.testing.expectEqualStrings(
        "DNS resolved example.com",
        CapturingLogger.lastMessage(),
    );
}

test "writef discards records when argument formatting replaces logging" {
    CapturingLogger.reset();
    ReplacementLogger.reset();
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    defer logging.deinit();

    CapturingLogger.reset();
    logging.writef(.debug, "{s}", .{ReconfiguringValue{}});

    try std.testing.expectEqualStrings(
        "",
        CapturingLogger.lastMessage(),
    );
    try std.testing.expect(ReplacementLogger.saw_initialization);
    try std.testing.expect(!ReplacementLogger.saw_secret);
}

test "writef infers array and dictionary debug representations" {
    CapturingLogger.reset();
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    defer logging.deinit();

    const endpoints = [_]api.Endpoint{
        .{ .address = "alpha.example", .port = 1 },
        .{ .address = "beta.example", .port = 2 },
    };
    logging.writef(.notice, "Array: {s}", .{&endpoints});
    try std.testing.expectEqualStrings(
        "Array: [alpha.example:1, beta.example:2]",
        CapturingLogger.lastMessage(),
    );

    var dictionary = std.StringHashMap(api.Endpoint).init(std.testing.allocator);
    defer dictionary.deinit();
    try dictionary.put("key", .{ .address = "value.example", .port = 3 });
    logging.writef(.notice, "Dictionary: {s}", .{&dictionary});
    try std.testing.expectEqualStrings(
        "Dictionary: [key: value.example:3]",
        CapturingLogger.lastMessage(),
    );

    const addresses = [_]api.Address{
        api.Address.parseRaw("one.example").?,
        api.Address.parseRaw("two.example").?,
    };
    logging.writef(.notice, "Addresses: {s}", .{&addresses});
    try std.testing.expectEqualStrings(
        "Addresses: [one.example, two.example]",
        CapturingLogger.lastMessage(),
    );

    logging.init(logging.default_options, false, CapturingLogger.log, null);
    logging.writef(.notice, "Array: {s}", .{&endpoints});
    try std.testing.expectEqualStrings(
        "Array: <redacted>",
        CapturingLogger.lastMessage(),
    );
}

test "writef recognizes generated sensitive models without generated methods" {
    CapturingLogger.reset();
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    defer logging.deinit();

    const subnets = [_]api.Subnet{api.Subnet.parseRaw("10.0.0.2/24").?};
    const settings = api.IPSettings{ .subnets = &subnets };
    logging.writef(.notice, "Settings: {s}", .{settings});
    try std.testing.expectEqualStrings(
        "Settings: addrs [10.0.0.2/24], includedRoutes=[], excludedRoutes=[]",
        CapturingLogger.lastMessage(),
    );

    logging.init(logging.default_options, false, CapturingLogger.log, null);
    logging.writef(.notice, "Settings: {s}", .{settings});
    try std.testing.expectEqualStrings(
        "Settings: <redacted>",
        CapturingLogger.lastMessage(),
    );

    const credentials = api.OpenVPNCredentials{
        .username = "alice",
        .password = "secret",
        .otp_method = .none,
    };
    logging.writef(.notice, "Credentials: {s}", .{credentials});
    try std.testing.expectEqualStrings(
        "Credentials: OpenVPNCredentials",
        CapturingLogger.lastMessage(),
    );

    logging.init(logging.default_options, true, CapturingLogger.log, null);
    logging.writef(.notice, "Credentials: {s}", .{credentials});
    try std.testing.expect(std.mem.indexOf(u8, CapturingLogger.lastMessage(), "secret") != null);
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    logging.writef(.notice, "Credentials: {s}", .{credentials});
    try std.testing.expectEqualStrings("Credentials: OpenVPNCredentials", CapturingLogger.lastMessage());

    const module = api.TaggedModule{ .DNS = .{} };
    logging.writef(.notice, "Module: {s}", .{module});
    try std.testing.expect(std.mem.startsWith(
        u8,
        CapturingLogger.lastMessage(),
        "Module: DNSModule(id=",
    ));
}

test "connection context is copied and nested scopes restore their caller" {
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    defer logging.deinit();
    const profile = "11111111-1111-1111-1111-111111111111".*;
    const profile_id: ?api.UUID = profile;
    const outer = logging.enter(profile_id);
    logging.write(.info, "connected");
    try std.testing.expectEqualStrings("connected", CapturingLogger.lastMessage());
    try std.testing.expectEqualStrings(&profile, &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
    const inner = logging.enter(null);
    logging.write(.info, "global");
    try std.testing.expectEqualStrings("global", CapturingLogger.lastMessage());
    try std.testing.expect(CapturingLogger.profile_id == null);
    inner.leave();
    try std.testing.expectEqualDeep(profile_id, (logging.currentContext() orelse return error.TestUnexpectedResult).profile_id);
    outer.leave();
    try std.testing.expectEqualDeep(@as(?api.LogContext, null), logging.currentContext());
}

test "callback receives full profile UUID separately from unprefixed messages" {
    logging.init(logging.default_options, false, CapturingLogger.log, null);
    defer logging.deinit();
    const scope = logging.enter("abcdef12-1111-1111-1111-111111111111".*);
    defer scope.leave();
    logging.write(.info, "connected");
    try std.testing.expectEqualStrings("connected", CapturingLogger.lastMessage());
    try std.testing.expectEqualStrings("abcdef12-1111-1111-1111-111111111111", &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
    logging.writef(.info, "Value: {d}", .{42});
    try std.testing.expectEqualStrings("Value: 42", CapturingLogger.lastMessage());
    logging.writeCString(.info, "foreign");
    try std.testing.expectEqualStrings("foreign", CapturingLogger.lastMessage());
    try std.testing.expectEqualStrings("abcdef12-1111-1111-1111-111111111111", &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
}

test "callback receives configured formatting exactly once" {
    logging.init(logOptions(.{ .format = "%c %m", .max_level = .debug }), false, CapturingLogger.log, null);
    defer logging.deinit();
    logging.write(.info, "global");
    try std.testing.expectEqualStrings("[GLOBAL] global", CapturingLogger.lastMessage());
    const scope = logging.enter("abcdef12-1111-1111-1111-111111111111".*);
    defer scope.leave();
    logging.write(.info, "literal %c");
    try std.testing.expectEqualStrings("[ABCDEF12] literal %c", CapturingLogger.lastMessage());
    try std.testing.expectEqualStrings("abcdef12-1111-1111-1111-111111111111", &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
}

test "connection context does not leak into another thread" {
    const outer = logging.enter("11111111-1111-1111-1111-111111111111".*);
    defer outer.leave();
    var isolated = false;
    const worker = try std.Thread.spawn(.{}, struct {
        fn run(result: *bool) void {
            result.* = logging.currentContext() == null;
            const scope = logging.enter("22222222-2222-2222-2222-222222222222".*);
            defer scope.leave();
        }
    }.run, .{&isolated});
    worker.join();
    try std.testing.expect(isolated);
    try std.testing.expectEqualStrings("11111111-1111-1111-1111-111111111111", &(logging.currentContext() orelse return error.TestUnexpectedResult).profile_id.?);
}

test "rejected severity does not invoke a formatter or callback" {
    const Value = struct {
        pub fn logging_formatter(_: std.mem.Allocator, _: @This()) ![]const u8 {
            @panic("rejected formatter was evaluated");
        }
    };
    logging.init(logOptions(.{ .max_level = .info }), true, CapturingLogger.log, null);
    defer logging.deinit();
    logging.write(.info, "retained");
    logging.writef(.debug, "{s}", .{Value{}});
    logging.write(.debug, "ignored");
    logging.writeCString(.debug, "ignored");
    try std.testing.expectEqualStrings("retained", CapturingLogger.lastMessage());
    logging.init(logging.default_options, true, CapturingLogger.log, null);
    logging.write(.debug, "enabled");
    try std.testing.expectEqualStrings("enabled", CapturingLogger.lastMessage());
}

test "explicit foreign profile overrides ambient context without changing it" {
    logging.init(logOptions(.{ .max_level = .info }), false, CapturingLogger.log, null);
    defer logging.deinit();
    const profile_id: ?api.UUID = "11111111-1111-1111-1111-111111111111".*;
    const scope = logging.enter(profile_id);
    defer scope.leave();
    logging.writeCStringWithProfile("22222222-2222-2222-2222-222222222222", .info, "foreign");
    try std.testing.expectEqualStrings("22222222-2222-2222-2222-222222222222", &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
    logging.writeCStringWithProfile(null, .info, "global");
    try std.testing.expect(CapturingLogger.profile_id == null);
    try std.testing.expectEqualDeep(profile_id, (logging.currentContext() orelse return error.TestUnexpectedResult).profile_id);
    logging.writeCStringWithProfile("22222222-2222-2222-2222-222222222222", .debug, "filtered");
    try std.testing.expectEqualStrings("global", CapturingLogger.lastMessage());
}

test "runtime log context overrides profile without changing ambient context" {
    logging.init(logOptions(.{ .max_level = .info }), false, CapturingLogger.log, null);
    defer logging.deinit();
    const profile_id: ?api.UUID = "11111111-1111-1111-1111-111111111111".*;
    const scope = logging.enter(profile_id);
    defer scope.leave();
    partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "inherited");
    try std.testing.expectEqualDeep(profile_id, CapturingLogger.profile_id);
    const context: partout_c.partout_log_context = .{
        .profile_id = "22222222-2222-2222-2222-222222222222",
        .category = "runtime",
    };
    partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, &context, "explicit");
    try std.testing.expectEqualStrings(std.mem.span(context.profile_id), &(CapturingLogger.profile_id orelse return error.TestUnexpectedResult));
    const json = partout_c.partout_log_live(0, partout_c.PartoutLogLevelInfo);
    try std.testing.expect(json != null);
    defer std.heap.c_allocator.free(std.mem.span(json));
    try std.testing.expect(std.mem.indexOf(u8, std.mem.span(json), std.mem.span(context.profile_id)) != null);
    partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, &.{ .profile_id = null, .category = null }, "global");
    try std.testing.expect(CapturingLogger.profile_id == null);
    try std.testing.expectEqualDeep(profile_id, (logging.currentContext() orelse return error.TestUnexpectedResult).profile_id);
}

test "runtime text is persisted and forwarded unchanged" {
    const Callback = struct {
        var saw_category = false;
        fn log(ctx: ?*anyopaque, level: c_int, context: ?*const partout_c.partout_log_context, message: [*:0]const u8) callconv(.c) void {
            saw_category = if (if (context) |value| value.category else null) |value| std.mem.eql(u8, std.mem.span(value), "runtime") else false;
            // Host code must be able to reenter logging without deadlocking.
            std.testing.expect(logging.hasLogger()) catch unreachable;
            CapturingLogger.log(ctx, level, context, message);
        }
    };
    for ([_]bool{ false, true }) |private_data| {
        var tmp = std.testing.tmpDir(.{ .iterate = true });
        defer tmp.cleanup();
        const path = try logFilePath(tmp.dir);
        defer std.testing.allocator.free(path);
        var args = std.mem.zeroes(partout_c.partout_log_options);
        args.level = partout_c.PartoutLogLevelInfo;
        args.private_data = private_data;
        args.callback = @ptrCast(&Callback.log);
        partout_c.partout_log_init(&args);
        defer logging.deinit();
        const message = "caller-formatted secret 🐈\r\nsecond line";
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, &.{ .profile_id = null, .category = "runtime" }, message);
        partout_c.partout_log_append(partout_c.PartoutLogLevelDebug, null, "filtered");
        partout_c.partout_log_append(-1, null, "invalid");
        try std.testing.expect(Callback.saw_category);
        try std.testing.expectEqualStrings(message, CapturingLogger.lastMessage());
        try std.testing.expect(partout_c.partout_log_flush(path.ptr));
        const text = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(1024));
        defer std.testing.allocator.free(text);
        try std.testing.expect(std.mem.indexOf(u8, text, message) != null);
        try expectLiveMessages(&.{ "Partout initialized", message });
        logging.write(.info, "core message");
        try std.testing.expect(!Callback.saw_category);
    }
}

test "native persistence does not require a runtime callback" {
    logging.init(logOptions(.{ .max_level = .info }), false, null, null);
    defer logging.deinit();
    try std.testing.expect(logging.hasLogger());
    logging.writef(.info, "{s}", .{"native only"});
    try expectLiveMessages(&.{ "Partout initialized", "native only" });
}

test "duration logging omits zero components and retains zero seconds" {
    logging.init(logOptions(.{ .max_level = .info }), false, &CapturingLogger.log, null);
    defer logging.deinit();
    const cases = .{
        .{ 0, "elapsed 0s" },      .{ 1, "elapsed 1s" },
        .{ 60, "elapsed 1m" },     .{ 61, "elapsed 1m1s" },
        .{ 3600, "elapsed 1h" },   .{ 3601, "elapsed 1h1s" },
        .{ 3660, "elapsed 1h1m" }, .{ 3661, "elapsed 1h1m1s" },
    };
    inline for (cases) |case| {
        logging.logTimeSeconds(.info, "elapsed ", case[0]);
        try std.testing.expectEqualStrings(case[1], CapturingLogger.lastMessage());
    }
    logging.logTimeSeconds(.info, "elapsed ", -1);
    try std.testing.expectEqualStrings("elapsed 0s", CapturingLogger.lastMessage());
    logging.logTimeMs(.info, "elapsed ", 1999);
    try std.testing.expectEqualStrings("elapsed 1s", CapturingLogger.lastMessage());
}

test "local logger reuses API options and preserves native defaults and integer ranges" {
    try std.testing.expect(logging.LocalLogger.Options == api.LogOptions);
    const defaults = logging.default_options;
    try std.testing.expectEqualStrings("%m", defaults.format);
    try std.testing.expectEqual(api.LogLevel.debug, defaults.max_level);
    try std.testing.expectEqual(@as(u64, 5 * 1024 * 1024), defaults.max_size);
    try std.testing.expectEqual(@as(u64, 1000), defaults.max_history_lines);
    try std.testing.expectEqual(@as(u64, 256 * 1024), defaults.max_pending_bytes);
    try std.testing.expectEqual(@as(u64, 256 * 1024), defaults.max_history_bytes);
    try std.testing.expect(defaults.max_age == 0);

    var options = defaults;
    options.max_history_lines = std.math.maxInt(u64);
    options.max_age = std.math.maxInt(u64);
    var decoded = try options.clone(std.testing.allocator);
    defer decoded.deinit(std.testing.allocator);
    try std.testing.expectEqual(options.max_history_lines, decoded.max_history_lines);
    try std.testing.expectEqual(options.max_age, decoded.max_age);
    var logger = try logging.LocalLogger.init(std.testing.allocator, decoded);
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "retained" });
    const json = try logger.liveJSON(std.testing.allocator, 0, .info, std.math.maxInt(i64));
    defer std.testing.allocator.free(json);
    try std.testing.expect(std.mem.indexOf(u8, json, "retained") != null);
}

test "local logger filters before validating or buffering and copies identity" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_level = .info }));
    defer logger.deinit();
    try std.testing.expect(!try logger.append(.{ .level = .debug, .message = "\xff", .timestamp_ms = 0 }));
    var message = "hello".*;
    try std.testing.expect(try logger.append(.{ .context = .{ .profile_id = "11111111-1111-1111-1111-111111111111".* }, .level = .info, .message = &message, .timestamp_ms = 123 }));
    message[0] = 'X';
    try std.testing.expectEqualStrings("hello\n", logger.pending.items[0]);
    try std.testing.expectError(error.InvalidMessage, logger.append(.{ .level = .info, .message = "\xff", .timestamp_ms = 0 }));
}

test "persisted runtime messages retain their existing context prefix once" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer logger.deinit();
    const messages = [_][]const u8{ "[GLOBAL] initialized", "[ABCDEF12] connected" };
    for (messages, 0..) |message, index| {
        _ = try logger.append(.{ .context = .{ .category = "runtime" }, .level = .info, .message = message, .timestamp_ms = 0 });
        const expected = try std.fmt.allocPrint(std.testing.allocator, "{s}\n", .{message});
        defer std.testing.allocator.free(expected);
        try std.testing.expectEqualStrings(expected, logger.pending.items[index]);
        try std.testing.expectEqualStrings(message, logger.history.items[index].message);
    }
}

test "configured format is copied and shared by persistence and live output" {
    var format = "%t|%u|%l|%c %m".*;
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .format = &format }));
    defer logger.deinit();
    @memset(&format, 'X');
    _ = try logger.append(.{ .context = .{ .profile_id = "abcdef12-1111-1111-1111-111111111111".* }, .level = .info, .message = "literal %t", .timestamp_ms = 3000 });
    const text = logger.pending.items[0];
    try std.testing.expectEqual(@as(u8, ':'), text[2]);
    try std.testing.expectEqual(@as(u8, ':'), text[5]);
    try std.testing.expectEqualStrings("|3000|info|[ABCDEF12] literal %t\n", text[8..]);
    try std.testing.expectEqualStrings("literal %t", logger.history.items[0].message);
    const json = try logger.liveJSON(std.testing.allocator, 0, .info, 3001);
    defer std.testing.allocator.free(json);
    const parsed = try std.json.parseFromSlice(std.json.Value, std.testing.allocator, json, .{});
    defer parsed.deinit();
    try std.testing.expectEqualStrings(text[0 .. text.len - 1], parsed.value.array.items[0].object.get("message").?.string);
}

test "log format preserves literal text and does not expand message tokens" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .format = "%c %m | %x %" }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "%t" });
    try std.testing.expectEqualStrings("[GLOBAL] %t | %x %\n", logger.pending.items[0]);
}

test "local logger bounds its queue and reuses capacity after flushing" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_pending_bytes = 2 * "a\n".len }));
    defer logger.deinit();
    var other = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer other.deinit();
    _ = try logger.append(.{ .level = .info, .message = "a", .timestamp_ms = 0 });
    _ = try logger.append(.{ .level = .info, .message = "b", .timestamp_ms = 0 });
    try std.testing.expectError(error.PendingFull, logger.append(.{ .level = .info, .message = "c", .timestamp_ms = 0 }));
    try logger.flushFile(.{}, path);
    try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    _ = try logger.append(.{ .level = .info, .message = "c", .timestamp_ms = 0 });
    try logger.flushFile(.{}, path);
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(contents);
    try std.testing.expectEqualStrings("a\nb\nc\n", contents);
    try std.testing.expectEqual(@as(usize, 0), other.pending_bytes);
}

test "local logger uses Swift archive names retains files and resumes" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "unrelated.log", .data = "keep" });
    const options = logOptions(.{ .max_size = 6 });
    var logger = try logging.LocalLogger.init(std.testing.allocator, options);
    defer logger.deinit();
    for ([_][]const u8{ "éé", "ab", "oversized" }) |message| {
        _ = try logger.append(.{ .level = .info, .message = message, .timestamp_ms = 0 });
    }
    try logger.flushFile(.{}, path);
    const oversized = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(oversized);
    try std.testing.expectEqualStrings("oversized\n", oversized);
    try expectArchives(tmp.dir, &.{ "éé\n", "ab\n" });
    var resumed = try logging.LocalLogger.init(std.testing.allocator, options);
    defer resumed.deinit();
    _ = try resumed.append(.{ .level = .info, .message = "end", .timestamp_ms = 0 });
    try resumed.flushFile(.{}, path);
    const last = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(last);
    try std.testing.expectEqualStrings("end\n", last);
    try expectArchives(tmp.dir, &.{ "éé\n", "ab\n", "oversized\n" });
    const unrelated = try tmp.dir.readFileAlloc(std.testing.io, "unrelated.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(unrelated);
    try std.testing.expectEqualStrings("keep", unrelated);
}

test "local logger file failure leaves pending data for retry" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    try tmp.dir.createDir(std.testing.io, "tunnel.log", .default_dir);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "retry", .timestamp_ms = 0 });
    if (logger.flushFile(.{}, path)) |_| return error.ExpectedFailure else |_| {}
    try std.testing.expect(logger.pending_bytes > 0);
    try tmp.dir.deleteDir(std.testing.io, "tunnel.log");
    try logger.flushFile(.{}, path);
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(contents);
    try std.testing.expectEqualStrings("retry\n", contents);
}

test "local logger rejects invalid bounds and oversized records without mutation" {
    try std.testing.expectError(error.InvalidOptions, logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_pending_bytes = 0 })));
    try std.testing.expectError(error.InvalidOptions, logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_size = 0 })));
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_pending_bytes = "\n".len }));
    defer logger.deinit();
    try std.testing.expectError(error.RecordTooLarge, logger.append(.{ .level = .info, .message = "too long", .timestamp_ms = 0 }));
    try std.testing.expectEqual(@as(usize, 0), logger.pending.items.len);
    try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    try std.testing.expect(try logger.append(.{ .level = .info, .message = "", .timestamp_ms = 0 }));
}

test "partial flush acknowledges only complete records and preserves order" {
    const Fault = struct {
        fn write(file: *portable_c.FILE, bytes: []const u8) error{InputOutput}!void {
            if (std.mem.eql(u8, bytes, "two\n")) return error.InputOutput;
            try logging.FileWriter.writeDefault(file, bytes);
        }
    };
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_level = .info }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "one", .timestamp_ms = 0 });
    _ = try logger.append(.{ .level = .debug, .message = "filtered", .timestamp_ms = 1 });
    _ = try logger.append(.{ .level = .@"error", .message = "two", .timestamp_ms = 2 });
    _ = try logger.append(.{ .level = .info, .message = "three", .timestamp_ms = 3 });
    const faulty_io = logging.FileWriter{ .write = Fault.write };
    try std.testing.expectError(error.InputOutput, logger.flushFile(faulty_io, path));
    try std.testing.expectEqual(@as(usize, 2), logger.pending.items.len);
    try logger.flushFile(.{}, path);
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(1024));
    defer std.testing.allocator.free(contents);
    try std.testing.expectEqualStrings("one\ntwo\nthree\n", contents);
    try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
}

test "directory flush preserves partial appends when retrying failed records" {
    const Fault = struct {
        fn write(file: *portable_c.FILE, bytes: []const u8) error{InputOutput}!void {
            try logging.FileWriter.writeDefault(file, bytes[0..@min(5, bytes.len)]);
            return error.InputOutput;
        }

        fn unacknowledgedWrite(file: *portable_c.FILE, bytes: []const u8) error{InputOutput}!void {
            try logging.FileWriter.writeDefault(file, bytes);
            return error.InputOutput;
        }
    };
    for ([_]bool{ false, true }) |partial| {
        for ([_]bool{ false, true }) |rotate| {
            var tmp = std.testing.tmpDir(.{ .iterate = true });
            defer tmp.cleanup();
            const path = try logFilePath(tmp.dir);
            defer std.testing.allocator.free(path);
            if (rotate) {
                const file = try tmp.dir.createFile(std.testing.io, "tunnel.log", .{});
                defer file.close(std.testing.io);
                try file.setLength(std.testing.io, 5 * 1024 * 1024);
            }
            var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
            defer logger.deinit();
            if (!rotate) {
                _ = try logger.append(.{ .level = .info, .message = "before", .timestamp_ms = 0 });
                try logger.flushFile(.{}, path);
            }
            _ = try logger.append(.{ .level = .info, .message = "retry", .timestamp_ms = 1 });
            var faulty_io: logging.FileWriter = .{};
            if (partial) faulty_io.write = Fault.write else faulty_io.write = Fault.unacknowledgedWrite;
            try std.testing.expectError(error.InputOutput, logger.flushFile(faulty_io, path));
            try std.testing.expectError(error.InputOutput, logger.flushFile(faulty_io, path));
            try std.testing.expect(logger.pending_bytes > 0);
            try logger.flushFile(.{}, path);
            try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
            const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(1024));
            defer std.testing.allocator.free(contents);
            const expected = if (partial)
                (if (rotate) "retryretryretry\n" else "before\nretryretryretry\n")
            else
                (if (rotate) "retry\nretry\nretry\n" else "before\nretry\nretry\nretry\n");
            try std.testing.expectEqualStrings(expected, contents);

            const other_path = try std.fs.path.join(std.testing.allocator, &.{ std.fs.path.dirname(path).?, "other", "tunnel.log" });
            defer std.testing.allocator.free(other_path);
            _ = try logger.append(.{ .level = .info, .message = "other", .timestamp_ms = 2 });
            try logger.flushFile(.{}, other_path);
            const other = try tmp.dir.readFileAlloc(std.testing.io, "other/tunnel.log", std.testing.allocator, .limited(1024));
            defer std.testing.allocator.free(other);
            try std.testing.expectEqualStrings("other\n", other);
        }
    }
}

fn logFilePath(dir: std.Io.Dir) ![:0]u8 {
    const directory = try dir.realPathFileAlloc(std.testing.io, ".", std.testing.allocator);
    defer std.testing.allocator.free(directory);
    return std.testing.allocator.printSentinel("{s}/tunnel.log", .{directory}, 0);
}

fn expectArchives(dir: std.Io.Dir, expected: []const []const u8) !void {
    var count: usize = 0;
    var iterator = dir.iterate();
    while (try iterator.next(std.testing.io)) |entry| {
        if (!std.mem.startsWith(u8, entry.name, "tunnel.log.")) continue;
        const suffix = entry.name["tunnel.log.".len..];
        const separator = std.mem.indexOfScalar(u8, suffix, '.') orelse return error.InvalidArchiveName;
        _ = try std.fmt.parseInt(i64, suffix[0..separator], 10);
        const prefix = suffix[separator + 1 ..];
        try std.testing.expectEqual(8, prefix.len);
        for (prefix) |char| try std.testing.expect(std.ascii.isHex(char));
        const contents = try dir.readFileAlloc(std.testing.io, entry.name, std.testing.allocator, .limited(100));
        defer std.testing.allocator.free(contents);
        var matches: usize = 0;
        for (expected) |text| {
            if (std.mem.eql(u8, text, contents)) matches += 1;
        }
        try std.testing.expectEqual(@as(usize, 1), matches);
        count += 1;
    }
    try std.testing.expectEqual(expected.len, count);
}

test "local logger resumes Swift current file and retains its archive" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    const archive = "tunnel.log.1700000000.12345678-1234-4234-8234-123456789ABC";
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = archive, .data = "Swift archive\n" });
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "tunnel.log", .data = "Swift current\n" });
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "tunnel.log.notes", .data = "keep" });
    var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "Zig", .timestamp_ms = 0 });
    try logger.flushFile(.{}, path);
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(contents);
    try std.testing.expectEqualStrings("Swift current\nZig\n", contents);
    const archived = try tmp.dir.readFileAlloc(std.testing.io, archive, std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(archived);
    try std.testing.expectEqualStrings("Swift archive\n", archived);
    // Age is based on modification time, not the timestamp in the filename.
    const old = try tmp.dir.openFile(std.testing.io, archive, .{ .mode = .read_write });
    defer old.close(std.testing.io);
    try old.setTimestamps(std.testing.io, .{ .modify_timestamp = .{ .new = .{ .nanoseconds = 0 } } });
    const recent = "tunnel.log.1600000000.12345678-1234-4234-8234-123456789ABD";
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = recent, .data = "recent" });
    // With no maximum age even expired archives survive a flush.
    _ = try logger.append(.{ .level = .info, .message = "retained", .timestamp_ms = 1 });
    try logger.flushFile(.{}, path);
    _ = try tmp.dir.statFile(std.testing.io, archive, .{});
    logger.options.max_age = 3600;
    _ = try logger.append(.{ .level = .info, .message = "next", .timestamp_ms = 1 });
    try logger.flushFile(.{}, path);
    try std.testing.expectError(error.FileNotFound, tmp.dir.openFile(std.testing.io, archive, .{}));
    _ = try tmp.dir.statFile(std.testing.io, recent, .{});
    _ = try tmp.dir.statFile(std.testing.io, "tunnel.log", .{});
    const notes = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log.notes", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(notes);
    try std.testing.expectEqualStrings("keep", notes);
}

test "native persistence prunes archives using scalar retention options" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    logging.init(logOptions(.{ .max_level = .info }), false, null, null);
    defer logging.deinit();
    const archive = "tunnel.log.1700000000.12345678-1234-4234-8234-123456789ABC";
    for ([_]u64{ 0, 3600, 0, 1 }) |age| {
        {
            const file = try tmp.dir.createFile(std.testing.io, archive, .{});
            defer file.close(std.testing.io);
            try file.setTimestamps(std.testing.io, .{ .modify_timestamp = .{ .new = .{ .nanoseconds = 0 } } });
        }
        var args = std.mem.zeroes(partout_c.partout_log_options);
        args.level = partout_c.PartoutLogLevelInfo;
        args.max_age_seconds = age;
        partout_c.partout_log_init(&args);
        args.max_age_seconds = std.math.maxInt(u64); // Initialization copies the settings.
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "flush");
        try std.testing.expect(partout_c.partout_log_flush(path.ptr));
        if (age != 0) {
            try std.testing.expectError(error.FileNotFound, tmp.dir.statFile(std.testing.io, archive, .{}));
        } else {
            _ = try tmp.dir.statFile(std.testing.io, archive, .{});
        }
        _ = try tmp.dir.statFile(std.testing.io, "tunnel.log", .{});
    }
}

test "zero maximum age keeps old live history" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_age = 0 }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "retained", .timestamp_ms = 1 });
    const json = try logger.liveJSON(std.testing.allocator, 0, .info, 6000);
    defer std.testing.allocator.free(json);
    try std.testing.expect(std.mem.indexOf(u8, json, "retained") != null);
}

test "live history survives flush and filters by time severity and retention" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_level = .debug, .max_history_lines = 3, .max_age = 2 }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "old", .timestamp_ms = 1000 });
    _ = try logger.append(.{ .level = .debug, .message = "debug", .timestamp_ms = 2000 });
    _ = try logger.append(.{ .context = .{ .profile_id = "11111111-1111-1111-1111-111111111111".* }, .level = .info, .message = "hello\nworld", .timestamp_ms = 3000 });
    _ = try logger.append(.{ .level = .@"error", .message = "latest", .timestamp_ms = 3001 });
    try logger.flushFile(.{}, path);
    try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    const json = try logger.liveJSON(std.testing.allocator, 3000, .info, 3001);
    defer std.testing.allocator.free(json);
    const parsed = try std.json.parseFromSlice(std.json.Value, std.testing.allocator, json, .{});
    defer parsed.deinit();
    const lines = parsed.value.array.items;
    try std.testing.expectEqual(@as(usize, 2), lines.len);
    var model = try api.LogLine.parseValue(std.testing.allocator, lines[0]);
    defer model.deinit(std.testing.allocator);
    try std.testing.expectEqual(@as(i64, 3000), model.timestamp_ms);
    try std.testing.expectEqualStrings("hello\nworld", model.message);
    try std.testing.expectEqualStrings("11111111-1111-1111-1111-111111111111", lines[0].object.get("context").?.object.get("profileId").?.string);
    try std.testing.expectEqual(@as(i64, 1), lines[1].object.get("level").?.integer);
    try std.testing.expect(lines[1].object.get("context") == null);
    var empty_context = try api.LogLine.parse(std.testing.allocator,
        \\{"context":{},"level":1,"message":"global","timestampMs":3001}
    );
    defer empty_context.deinit(std.testing.allocator);
    const context = empty_context.context orelse return error.TestUnexpectedResult;
    try std.testing.expect(context.profile_id == null);
    const expired = try logger.liveJSON(std.testing.allocator, 0, .debug, 6000);
    defer std.testing.allocator.free(expired);
    try std.testing.expectEqualStrings("[]", expired);
}

test "live history bounds bytes and continues when pending queue is full" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_pending_bytes = 6, .max_history_bytes = 5 }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "first", .timestamp_ms = 0 });
    try std.testing.expectError(error.PendingFull, logger.append(.{ .level = .info, .message = "last", .timestamp_ms = 1 }));
    const json = try logger.liveJSON(std.testing.allocator, 0, .info, 1);
    defer std.testing.allocator.free(json);
    try std.testing.expect(std.mem.indexOf(u8, json, "last") != null);
    try std.testing.expect(std.mem.indexOf(u8, json, "first") == null);
}

test "runtime live log ABI returns owned JSON" {
    logging.init(logOptions(.{ .max_level = .info }), false, null, null);
    defer logging.deinit();
    const live = partout_c.partout_log_live(0, partout_c.PartoutLogLevelInfo);
    try std.testing.expect(live != null);
    defer std.heap.c_allocator.free(std.mem.span(live));
    try std.testing.expect(std.mem.indexOf(u8, std.mem.span(live), "Partout initialized") != null);
    try std.testing.expect(partout_c.partout_log_live(0, -1) == null);
}

test "log context scope preserves an empty context" {
    const scope = logging.enterContext(.{});
    defer scope.leave();
    const captured = logging.currentContext();
    try std.testing.expect(captured != null);
    const inner = logging.enter(null);
    try std.testing.expect(logging.currentContext() == null);
    inner.leave();
    try std.testing.expectEqualDeep(captured, logging.currentContext());
}

test "log level model rejects invalid severity" {
    try std.testing.expect(api.LogLevel.parseFromRaw(-1) == null);
    try std.testing.expect(api.LogLevel.parseFromRaw(5) == null);
}

test "runtime logging limits override defaults through init" {
    const cases = [_]struct { file_bytes: u64, history_lines: usize, history_bytes: usize, retained: usize }{
        .{ .file_bytes = 1, .history_lines = 2, .history_bytes = 4, .retained = 2 },
        .{ .file_bytes = 0, .history_lines = 1, .history_bytes = 0, .retained = 1 },
        .{ .file_bytes = 0, .history_lines = 0, .history_bytes = 3, .retained = 1 },
        .{ .file_bytes = 0, .history_lines = 0, .history_bytes = 0, .retained = 4 },
    };
    for (cases) |case| {
        var args = std.mem.zeroes(partout_c.partout_log_options);
        args.level = partout_c.PartoutLogLevelInfo;
        args.max_file_bytes = case.file_bytes;
        args.max_history_lines = case.history_lines;
        args.max_history_bytes = case.history_bytes;
        partout_c.partout_log_init(&args);
        defer logging.deinit();
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "aa");
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "bb");
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "cc");
        const json = partout_c.partout_log_live(0, partout_c.PartoutLogLevelInfo);
        try std.testing.expect(json != null);
        defer std.heap.c_allocator.free(std.mem.span(json));
        const parsed = try std.json.parseFromSlice(std.json.Value, std.testing.allocator, std.mem.span(json), .{});
        defer parsed.deinit();
        try std.testing.expectEqual(case.retained, parsed.value.array.items.len);
        try std.testing.expectEqualStrings("cc", parsed.value.array.items[case.retained - 1].object.get("message").?.string);
        var tmp = std.testing.tmpDir(.{ .iterate = true });
        defer tmp.cleanup();
        const path = try logFilePath(tmp.dir);
        defer std.testing.allocator.free(path);
        try std.testing.expect(partout_c.partout_log_flush(path.ptr));
        var iterator = tmp.dir.iterate();
        var files: usize = 0;
        while (try iterator.next(std.testing.io)) |_| files += 1;
        try std.testing.expectEqual(@as(usize, if (case.file_bytes == 1) 4 else 1), files);
    }
}

test "runtime log update validates arguments and changes filtering and privacy" {
    logging.deinit();
    try std.testing.expect(!partout_c.partout_log_private_data());
    try std.testing.expect(!partout_c.partout_log_update(partout_c.PartoutLogLevelInfo, true));
    logging.init(logOptions(.{ .max_level = .info }), false, CapturingLogger.log, null);
    defer logging.deinit();
    try std.testing.expect(!partout_c.partout_log_private_data());
    for ([_]c_int{ -1, 5 }) |level| {
        try std.testing.expect(!partout_c.partout_log_update(level, true));
        try std.testing.expect(!logging.logsPrivateData());
    }
    try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelDebug, true));
    try std.testing.expect(logging.logsPrivateData());
    try std.testing.expect(partout_c.partout_log_private_data());
    logging.write(.debug, "accepted");
    try std.testing.expectEqualStrings("accepted", CapturingLogger.lastMessage());
    try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelInfo, false));
    try std.testing.expect(!logging.logsPrivateData());
    try std.testing.expect(!partout_c.partout_log_private_data());
    logging.write(.debug, "filtered");
    try std.testing.expectEqualStrings("accepted", CapturingLogger.lastMessage());
    logging.write(.info, "same callback");
    try std.testing.expectEqualStrings("same callback", CapturingLogger.lastMessage());
}

test "local reset clears pending history and current file but preserves archives" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "before first flush" });
    try logger.reset();
    try std.testing.expectEqual(@as(usize, 0), logger.pending.items.len);
    try std.testing.expectEqual(@as(usize, 0), logger.history.items.len);
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    const archive = "tunnel.log.1.11111111-1111-1111-1111-111111111111";
    try tmp.dir.writeFile(std.testing.io, .{ .sub_path = archive, .data = "archive" });
    _ = try logger.append(.{ .level = .info, .message = "persisted secret" });
    try logger.flushFile(.{}, path);
    _ = try logger.append(.{ .level = .info, .message = "pending secret" });
    try logger.reset();
    try std.testing.expectEqual(@as(usize, 0), logger.pending_bytes);
    try std.testing.expectEqual(@as(usize, 0), logger.history_bytes);
    try std.testing.expectEqual(@as(u64, 0), (try tmp.dir.statFile(std.testing.io, "tunnel.log", .{})).size);
    _ = try logger.append(.{ .level = .info, .message = "public" });
    try logger.flushFile(.{}, path);
    const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(contents);
    try std.testing.expectEqualStrings("public\n", contents);
    const archived = try tmp.dir.readFileAlloc(std.testing.io, archive, std.testing.allocator, .limited(100));
    defer std.testing.allocator.free(archived);
    try std.testing.expectEqualStrings("archive", archived);
}

test "local reset reports truncation failure after clearing memory" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logging.default_options);
    defer logger.deinit();
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    _ = try logger.append(.{ .level = .info, .message = "secret" });
    try logger.flushFile(.{}, path);
    _ = try logger.append(.{ .level = .info, .message = "pending" });
    try tmp.dir.deleteFile(std.testing.io, "tunnel.log");
    try tmp.dir.createDir(std.testing.io, "tunnel.log", .default_dir);
    if (logger.reset()) return error.TestUnexpectedResult else |_| {}
    try std.testing.expectEqual(@as(usize, 0), logger.pending.items.len);
    try std.testing.expectEqual(@as(usize, 0), logger.history.items.len);
}

fn expectLiveMessages(expected: []const []const u8) !void {
    const json = partout_c.partout_log_live(0, partout_c.PartoutLogLevelDebug);
    try std.testing.expect(json != null);
    defer std.heap.c_allocator.free(std.mem.span(json));
    const parsed = try std.json.parseFromSlice(std.json.Value, std.testing.allocator, std.mem.span(json), .{});
    defer parsed.deinit();
    try std.testing.expectEqual(expected.len, parsed.value.array.items.len);
    for (expected, parsed.value.array.items) |message, line| {
        try std.testing.expectEqualStrings(message, line.object.get("message").?.string);
    }
}

test "runtime updates preserve history and invalidate formatting across privacy reset" {
    logging.init(logging.default_options, false, null, null);
    defer logging.deinit();
    logging.write(.debug, "debug history");
    try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelInfo, false));
    try expectLiveMessages(&.{ "Partout initialized", "debug history" });
    try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelDebug, true));
    try expectLiveMessages(&.{ "Partout initialized", "debug history" });
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    try std.testing.expect(partout_c.partout_log_flush(path.ptr));
    const Value = struct {
        pub fn logging_formatter(allocator: std.mem.Allocator, _: @This()) ![]const u8 {
            try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelDebug, false));
            return allocator.dupe(u8, "stale secret");
        }
    };
    logging.writef(.info, "{s}", .{Value{}});
    try expectLiveMessages(&.{});
    try std.testing.expectEqual(@as(u64, 0), (try tmp.dir.statFile(std.testing.io, "tunnel.log", .{})).size);
    logging.write(.info, "public");
    try std.testing.expect(partout_c.partout_log_flush(path.ptr));
    try expectLiveMessages(&.{"public"});
    // A failed reset still applies privacy and filtering settings and clears memory.
    try std.testing.expect(partout_c.partout_log_update(partout_c.PartoutLogLevelDebug, true));
    try tmp.dir.deleteFile(std.testing.io, "tunnel.log");
    try tmp.dir.createDir(std.testing.io, "tunnel.log", .default_dir);
    try std.testing.expect(!partout_c.partout_log_update(partout_c.PartoutLogLevelInfo, false));
    try std.testing.expect(!logging.logsPrivateData());
    try expectLiveMessages(&.{});
}

test "native logger resumes after diagnostics deletes or truncates the current file" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_size = 25 }));
    defer logger.deinit();
    for ([_]bool{ true, false }) |delete| {
        _ = try logger.append(.{ .level = .info, .message = "long previous record" });
        try logger.flushFile(.{}, path);
        if (delete) {
            try tmp.dir.deleteFile(std.testing.io, "tunnel.log");
        } else {
            try tmp.dir.writeFile(std.testing.io, .{ .sub_path = "tunnel.log", .data = "" });
        }
        _ = try logger.append(.{ .level = .info, .message = "new" });
        try logger.flushFile(.{}, path);
        const contents = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(100));
        defer std.testing.allocator.free(contents);
        try std.testing.expectEqualStrings("new\n", contents);
    }
}

test "live history owns category strings and counts their bytes" {
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_history_bytes = 14 }));
    defer logger.deinit();
    var category = "runtime".*;
    _ = try logger.append(.{ .context = .{ .category = &category }, .level = .info, .message = "message", .timestamp_ms = 1 });
    @memset(&category, 'x');
    try std.testing.expectEqualStrings("runtime", logger.history.items[0].context.?.category.?);
    try std.testing.expectEqual(@as(usize, 14), logger.history_bytes);
    _ = try logger.append(.{ .context = .{ .category = "other" }, .level = .info, .message = "second", .timestamp_ms = 2 });
    try std.testing.expectEqual(@as(usize, 1), logger.history.items.len);
    try std.testing.expectEqual(@as(usize, 11), logger.history_bytes);
    const json = try logger.liveJSON(std.testing.allocator, 0, .info, 2);
    defer std.testing.allocator.free(json);
    try std.testing.expect(std.mem.indexOf(u8, json, "\"category\":\"other\"") != null);
    try logger.reset();
    try std.testing.expectEqual(@as(usize, 0), logger.history_bytes);
}

test "category history cleans up after allocation failures" {
    const Test = struct {
        fn run(allocator: std.mem.Allocator) !void {
            var logger = try logging.LocalLogger.init(allocator, logOptions(.{ .max_history_lines = 1, .format = "%c%m" }));
            defer logger.deinit();
            _ = try logger.append(.{ .context = .{ .category = "first" }, .level = .info, .message = "one" });
            _ = try logger.append(.{ .context = .{ .category = "second" }, .level = .info, .message = "two" });
            const json = try logger.liveJSON(allocator, 0, .info, 0);
            allocator.free(json);
            try logger.reset();
        }
    };
    try std.testing.checkAllAllocationFailures(std.testing.allocator, Test.run, .{});
}

test "ABI restart appends initialization and preserves the stopped session" {
    var tmp = std.testing.tmpDir(.{ .iterate = true });
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    defer logging.deinit();
    var options = std.mem.zeroes(partout_c.partout_log_options);
    options.level = partout_c.PartoutLogLevelInfo;
    options.max_file_bytes = 500000;
    options.max_history_lines = 5000;
    options.max_history_bytes = 262144;
    options.max_pending_bytes = 262144;
    options.max_age_seconds = 86400;
    for (0..2) |session| {
        partout_c.partout_log_init(&options);
        try std.testing.expect(partout_c.partout_log_flush(path.ptr));
        if (session == 1) {
            const previous = try tmp.dir.readFileAlloc(std.testing.io, "tunnel.log", std.testing.allocator, .limited(1024));
            defer std.testing.allocator.free(previous);
            try std.testing.expectEqualStrings("Partout initialized\ncomplete session\nPartout initialized\n", previous);
        }
        partout_c.partout_log_append(partout_c.PartoutLogLevelInfo, null, "complete session");
        try std.testing.expect(partout_c.partout_log_flush(path.ptr));
    }
}

test "local logger persists rotates and resets" {
    var tmp = std.testing.tmpDir(.{});
    defer tmp.cleanup();
    const path = try logFilePath(tmp.dir);
    defer std.testing.allocator.free(path);
    var logger = try logging.LocalLogger.init(std.testing.allocator, logOptions(.{ .max_size = 4, .max_age = 1 }));
    defer logger.deinit();
    _ = try logger.append(.{ .level = .info, .message = "first", .timestamp_ms = 0 });
    try logger.flushFile(.{}, path);
    _ = try logger.append(.{ .level = .info, .message = "second", .timestamp_ms = 1 });
    try logger.flushFile(.{}, path);
    try logger.reset();
    try std.testing.expectEqual(@as(u64, 0), (try tmp.dir.statFile(std.testing.io, "tunnel.log", .{})).size);
}
