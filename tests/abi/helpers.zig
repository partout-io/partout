// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const core = @import("source").core;
const helpers = @import("source").abi_helpers;

const api = core.api;
const partout_c = helpers.partout_c;
const CompletionCode = partout_c.partout_completion_code;
const LoggingOptions = partout_c.partout_log_options;

test "ABI structs stay C-sized" {
    try std.testing.expect(@offsetOf(LoggingOptions, "level") == 0);
    try std.testing.expect(@offsetOf(LoggingOptions, "private_data") == @sizeOf(c_int));
    try std.testing.expect(@offsetOf(LoggingOptions, "format") == std.mem.alignForward(usize, @sizeOf(c_int) + @sizeOf(bool), @alignOf(?*anyopaque)));
    try std.testing.expect(@offsetOf(LoggingOptions, "max_file_bytes") == std.mem.alignForward(usize, @offsetOf(LoggingOptions, "format") + @sizeOf(?*anyopaque), @alignOf(u64)));
    try std.testing.expect(@offsetOf(LoggingOptions, "max_history_lines") == @offsetOf(LoggingOptions, "max_file_bytes") + @sizeOf(u64));
    try std.testing.expect(@offsetOf(LoggingOptions, "max_history_bytes") == @offsetOf(LoggingOptions, "max_history_lines") + @sizeOf(u64));
    try std.testing.expect(@offsetOf(LoggingOptions, "max_pending_bytes") == @offsetOf(LoggingOptions, "max_history_bytes") + @sizeOf(u64));
    try std.testing.expect(@offsetOf(LoggingOptions, "max_age_seconds") == @offsetOf(LoggingOptions, "max_pending_bytes") + @sizeOf(u64));
    try std.testing.expect(@offsetOf(LoggingOptions, "callback") == @offsetOf(LoggingOptions, "max_age_seconds") + @sizeOf(?*const u64));
    try std.testing.expect(@offsetOf(LoggingOptions, "ctx") == @offsetOf(LoggingOptions, "callback") + @sizeOf(?*anyopaque));
    try std.testing.expect(@sizeOf(CompletionCode) == @sizeOf(c_int));
}

test "ABI import error envelope includes parse error info" {
    const allocator = std.testing.allocator;
    var info: api.ParseErrorInfo = .{
        .name = "PrivateKey",
        .line = "PrivateKey = nope",
        .arguments = &.{"nope"},
    };
    const context = core.ImportContext.init(&info, null);

    const c_payload = helpers.importErrorPayloadAllocZ(
        allocator,
        error.Parsing,
        context,
    ) orelse return error.TestUnexpectedResult;
    const payload_json = std.mem.span(c_payload);
    defer allocator.free(payload_json);

    var envelope = try api.ABIEnvelope.parse(allocator, payload_json);
    defer envelope.deinit(allocator);
    try std.testing.expectEqual(api.PartoutErrorCode.parsing, envelope.code.?);

    var parsed_info = try api.ParseErrorInfo.parse(allocator, envelope.payload.?.bytes);
    defer parsed_info.deinit(allocator);
    try std.testing.expectEqualStrings("PrivateKey", parsed_info.name.?);
    try std.testing.expectEqualStrings("PrivateKey = nope", parsed_info.line.?);
    try std.testing.expectEqual(@as(usize, 1), parsed_info.arguments.len);
    try std.testing.expectEqualStrings("nope", parsed_info.arguments[0]);
}

test "ABI import error envelope preserves parse error sub-code in payload" {
    const allocator = std.testing.allocator;
    var info: api.ParseErrorInfo = .{
        .recognized_type = .WireGuard,
        .sub_code = api.WireGuardErrorCode.peerHasNoPublicKey.raw(),
        .line = "AllowedIPs = 0.0.0.0/0",
    };
    const context = core.ImportContext.init(&info, null);

    const c_payload = helpers.importErrorPayloadAllocZ(
        allocator,
        error.Parsing,
        context,
    ) orelse return error.TestUnexpectedResult;
    const payload_json = std.mem.span(c_payload);
    defer allocator.free(payload_json);

    var envelope = try api.ABIEnvelope.parse(allocator, payload_json);
    defer envelope.deinit(allocator);
    try std.testing.expectEqual(api.PartoutErrorCode.parsing, envelope.code.?);

    var parsed_info = try api.ParseErrorInfo.parse(allocator, envelope.payload.?.bytes);
    defer parsed_info.deinit(allocator);
    try std.testing.expectEqual(api.ModuleType.WireGuard, parsed_info.recognized_type.?);
    try std.testing.expectEqualStrings(api.WireGuardErrorCode.peerHasNoPublicKey.raw(), parsed_info.sub_code.?);
    try std.testing.expect(std.mem.indexOf(u8, envelope.payload.?.bytes, "\"recognizedType\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, envelope.payload.?.bytes, "\"subCode\"") != null);
}

test "ABI import errors map to stable public codes" {
    const allocator = std.testing.allocator;
    const context = core.ImportContext.init(null, null);
    const cases = .{
        .{ error.OutOfMemory, api.PartoutErrorCode.outOfMemory },
        .{ error.IdGeneration, api.PartoutErrorCode.unhandled },
        .{ error.InvalidJson, api.PartoutErrorCode.decoding },
        .{ error.InvalidProfile, api.PartoutErrorCode.decoding },
        .{ error.InvalidModel, api.PartoutErrorCode.encoding },
        .{ error.Stringify, api.PartoutErrorCode.encoding },
        .{ error.Parsing, api.PartoutErrorCode.parsing },
        .{ error.UnknownImportedModule, api.PartoutErrorCode.unknownImportedModule },
    };

    inline for (cases) |entry| {
        const c_payload = helpers.importErrorPayloadAllocZ(
            allocator,
            entry[0],
            context,
        ) orelse return error.TestUnexpectedResult;
        const payload_json = std.mem.span(c_payload);
        defer allocator.free(payload_json);

        var envelope = try api.ABIEnvelope.parse(allocator, payload_json);
        defer envelope.deinit(allocator);
        try std.testing.expectEqual(entry[1], envelope.code.?);
        if (entry[1] == .parsing) {
            var info = try api.ParseErrorInfo.parse(allocator, envelope.payload.?.bytes);
            defer info.deinit(allocator);
            try std.testing.expect(info.sub_code == null);
            try std.testing.expectEqual(@as(usize, 0), info.arguments.len);
        } else {
            try std.testing.expect(envelope.payload == null);
        }
    }
}

test "ABI daemon error callback formats structured codes" {
    const Recorder = struct {
        buffer: [128]u8 = undefined,
        len: usize = 0,

        fn record(ctx: ?*anyopaque, code: [*c]const u8) callconv(.c) void {
            const self: *@This() = @ptrCast(@alignCast(ctx.?));
            const raw = std.mem.span(code);
            @memcpy(self.buffer[0..raw.len], raw);
            self.len = raw.len;
        }
    };
    var recorder = Recorder{};
    var binding: helpers.BoundDaemonEvents = .{
        .binding = .{
            .ctx = &recorder,
            .set_last_error_code = Recorder.record,
        },
    };
    const events = binding.interface().?;
    events.last_error(events.ctx, api.openVPNErrorPair(.tlsFailure));
    try std.testing.expectEqualStrings("openVPN.tlsFailure", recorder.buffer[0..recorder.len]);
    events.last_error(events.ctx, .{ .code = .authentication });
    try std.testing.expectEqualStrings("authentication", recorder.buffer[0..recorder.len]);
}

test "ABI parsing payload preserves its own subcode and diagnostics" {
    const allocator = std.testing.allocator;
    const info: api.ParseErrorInfo = .{
        .recognized_type = .OpenVPN,
        .sub_code = api.OpenVPNErrorCode.unsupportedCompression.raw(),
        .name = "compress",
        .line = "compress lzo",
        .arguments = &.{"lzo"},
    };
    const c_payload = helpers.errorPayloadAllocZ(
        allocator,
        .{ .code = .parsing },
        &info,
    ) orelse return error.TestUnexpectedResult;
    defer allocator.free(std.mem.span(c_payload));
    var envelope = try api.ABIEnvelope.parse(allocator, std.mem.span(c_payload));
    defer envelope.deinit(allocator);
    try std.testing.expectEqual(api.PartoutErrorCode.parsing, envelope.code.?);
    var parsed_info = try api.ParseErrorInfo.parse(allocator, envelope.payload.?.bytes);
    defer parsed_info.deinit(allocator);
    try std.testing.expectEqualStrings("unsupportedCompression", parsed_info.sub_code.?);
    try std.testing.expectEqualStrings("compress", parsed_info.name.?);
    try std.testing.expectEqualStrings("compress lzo", parsed_info.line.?);
    try std.testing.expectEqualStrings("lzo", parsed_info.arguments[0]);
}

test "ABI import errors attach parsing information only to parsing failures" {
    const allocator = std.testing.allocator;
    var info: api.ParseErrorInfo = .{
        .recognized_type = .OpenVPN,
        .sub_code = "unsupportedCompression",
    };
    const context = core.ImportContext.init(&info, null);
    const cases = .{
        .{ error.Parsing, api.PartoutErrorCode.parsing },
        .{ error.InvalidJson, api.PartoutErrorCode.decoding },
        .{ error.InvalidProfile, api.PartoutErrorCode.decoding },
        .{ error.OutOfMemory, api.PartoutErrorCode.outOfMemory },
        .{ error.InvalidModel, api.PartoutErrorCode.encoding },
    };
    inline for (cases) |entry| {
        const c_payload = helpers.importErrorPayloadAllocZ(allocator, entry[0], context) orelse return error.TestUnexpectedResult;
        defer allocator.free(std.mem.span(c_payload));
        var envelope = try api.ABIEnvelope.parse(allocator, std.mem.span(c_payload));
        defer envelope.deinit(allocator);
        try std.testing.expectEqual(entry[1], envelope.code.?);
        if (entry[1] == .parsing) {
            var parsed_info = try api.ParseErrorInfo.parse(allocator, envelope.payload.?.bytes);
            defer parsed_info.deinit(allocator);
            try std.testing.expectEqualStrings(info.sub_code.?, parsed_info.sub_code.?);
        } else {
            try std.testing.expect(envelope.payload == null);
        }
    }
}

test "ABI error pair serializes without diagnostic context" {
    const allocator = std.testing.allocator;
    const c_payload = helpers.errorPayloadAllocZ(allocator, api.openVPNErrorPair(.passphraseRequired), null) orelse return error.TestUnexpectedResult;
    defer allocator.free(std.mem.span(c_payload));
    var envelope = try api.ABIEnvelope.parse(allocator, std.mem.span(c_payload));
    defer envelope.deinit(allocator);
    try std.testing.expectEqual(api.PartoutErrorCode.openVPN, envelope.code.?);
    try std.testing.expectEqualStrings("{\"subCode\":\"passphraseRequired\"}", envelope.payload.?.bytes);
}
