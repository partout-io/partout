// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const std = @import("std");

const source = @import("source");
const conn = source.net_connection;
const core = source.core;

const api = core.api;

const Importer = @import("source").abi.Importer;
const partout = @import("source").partout;

test "ABI registry imports raw OpenVPN profile through parser implementation" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const imported = try importer.importProfile(
        allocator,
        \\client
        \\remote vpn.example.com 1194 udp
        \\auth-user-pass
        \\<ca>
        \\-----BEGIN CERTIFICATE-----
        \\abc
        \\-----END CERTIFICATE-----
        \\</ca>
    ,
        "Imported OpenVPN",
        core.ImportContext.init(null, null),
    );
    defer allocator.free(imported);

    try std.testing.expectEqual(@as(u8, 0), imported[imported.len]);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"name\":\"Imported OpenVPN\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"type\":\"OpenVPN\"") != null);
    var profile = try api.Profile.parse(allocator, imported);
    defer profile.deinit(allocator);
    const module = conn.activeConnectionModule(&profile) orelse return error.TestUnexpectedResult;
    const module_id = module.id();
    try std.testing.expect(core.isGeneratedId(module_id[0..]));
    try std.testing.expect(!std.mem.eql(u8, module_id[0..], "openvpn"));
}

test "ABI registry preserves inline OpenVPN credentials in imported profiles" {
    const allocator = std.testing.allocator;
    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const cases = .{
        .{ "<auth-user-pass>\nusername\npassword\n</auth-user-pass>", "username", "password" },
        .{ "<AUTH-USER-PASS>\nusername\n</Auth-User-Pass>", "username", "" },
        .{ "<auth-user-pass>\n#username\n;password\n</auth-user-pass>", "#username", ";password" },
        .{ "<auth-user-pass>\nusername\n\n</auth-user-pass>", "username", "" },
        .{ "<auth-user-pass>\nold\nsecret\n</auth-user-pass>\n<auth-user-pass>\nnew\npassword\n</auth-user-pass>", "new", "password" },
    };
    inline for (cases) |entry| {
        const contents = "client\nremote vpn.example.com 1194 udp\n<ca>\n-----BEGIN CERTIFICATE-----\nabc\n-----END CERTIFICATE-----\n</ca>\n" ++ entry[0];
        const imported = try importer.importProfile(
            allocator,
            contents,
            "Inline credentials",
            core.ImportContext.init(null, null),
        );
        defer allocator.free(imported);
        var profile = try api.Profile.parse(allocator, imported);
        defer profile.deinit(allocator);
        const module = conn.activeConnectionModule(&profile) orelse return error.TestUnexpectedResult;
        const openvpn = switch (module.module.*) {
            .OpenVPN => |value| value,
            else => return error.TestUnexpectedResult,
        };
        try std.testing.expect(openvpn.configuration.?.auth_user_pass.?);
        const credentials = openvpn.credentials orelse return error.TestUnexpectedResult;
        try std.testing.expectEqualStrings(entry[1], credentials.username);
        try std.testing.expectEqualStrings(entry[2], credentials.password);
        try std.testing.expectEqual(api.OpenVPNCredentialsOTPMethod.none, credentials.otp_method);
    }
}

test "ABI registry imports raw WireGuard profile through parser implementation" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const imported = try importer.importProfile(
        allocator,
        \\[Interface]
        \\PrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=
        \\Address = 10.0.0.2/32
        \\DNS = 1.1.1.1
        \\
        \\[Peer]
        \\PublicKey = muwialz9E36nXp9qgbGIxwMrH+5Ovr8d7cutH8JHdvE=
        \\AllowedIPs = 0.0.0.0/0
        \\Endpoint = wg.example.com:51820
    ,
        "Imported WireGuard",
        core.ImportContext.init(null, null),
    );
    defer allocator.free(imported);

    try std.testing.expect(std.mem.indexOf(u8, imported, "\"name\":\"Imported WireGuard\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"type\":\"WireGuard\"") != null);
    var profile = try api.Profile.parse(allocator, imported);
    defer profile.deinit(allocator);
    const module = conn.activeConnectionModule(&profile) orelse return error.TestUnexpectedResult;
    const module_id = module.id();
    try std.testing.expect(core.isGeneratedId(module_id[0..]));
    try std.testing.expect(!std.mem.eql(u8, module_id[0..], "wireguard"));
}

test "ABI registry imports raw OpenVPN module through parser implementation" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const imported = try importer.importModule(allocator,
        \\client
        \\remote vpn.example.com 1194 udp
        \\auth-user-pass
        \\<ca>
        \\-----BEGIN CERTIFICATE-----
        \\abc
        \\-----END CERTIFICATE-----
        \\</ca>
    , core.ImportContext.init(null, null));
    defer allocator.free(imported);

    try std.testing.expectEqual(@as(u8, 0), imported[imported.len]);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"type\":\"OpenVPN\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"id\":\"") != null);
}

test "ABI registry imports raw WireGuard module through parser implementation" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const imported = try importer.importModule(allocator,
        \\[Interface]
        \\PrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=
        \\Address = 10.0.0.2/32
        \\DNS = 1.1.1.1
        \\
        \\[Peer]
        \\PublicKey = muwialz9E36nXp9qgbGIxwMrH+5Ovr8d7cutH8JHdvE=
        \\AllowedIPs = 0.0.0.0/0
        \\Endpoint = wg.example.com:51820
    , core.ImportContext.init(null, null));
    defer allocator.free(imported);

    try std.testing.expect(std.mem.indexOf(u8, imported, "\"type\":\"WireGuard\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, imported, "\"id\":\"") != null);
}

test "ABI registry exports TaggedModule through serializer implementation" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const imported = try importer.importModule(
        allocator,
        valid_wireguard_profile,
        core.ImportContext.init(null, null),
    );
    defer allocator.free(imported);
    var module = try api.TaggedModule.parse(allocator, imported);
    defer module.deinit(allocator);

    const exported = try importer.exportModule(allocator, &module);
    defer allocator.free(exported);

    try std.testing.expectEqual(@as(u8, 0), exported[exported.len]);
    try std.testing.expectEqualStrings(serialized_wireguard_profile, exported);
}

test "ABI importer reports parse error info for raw modules" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var info: api.ParseErrorInfo = .{};
    defer info.deinit(allocator);

    try std.testing.expectError(
        error.Parsing,
        importer.importModule(
            allocator,
            \\[Interface]
            \\PrivateKey = nope
        ,
            core.ImportContext.init(&info, null),
        ),
    );
    try std.testing.expectEqualStrings("PrivateKey", info.name.?);
    try std.testing.expectEqualStrings("PrivateKey = nope", info.line.?);
    try std.testing.expectEqual(@as(usize, 1), info.arguments.len);
    try std.testing.expectEqualStrings("nope", info.arguments[0]);
    try std.testing.expectEqualStrings(
        api.WireGuardErrorCode.interfaceHasInvalidPrivateKey.raw(),
        info.sub_code.?,
    );
}

test "ABI importer reports parse error info for raw profiles" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var info: api.ParseErrorInfo = .{};
    defer info.deinit(allocator);

    try std.testing.expectError(
        error.Parsing,
        importer.importProfile(
            allocator,
            \\[Interface]
            \\PrivateKey = nope
        ,
            null,
            core.ImportContext.init(&info, null),
        ),
    );
    try std.testing.expectEqualStrings("PrivateKey", info.name.?);
    try std.testing.expectEqualStrings("PrivateKey = nope", info.line.?);
    try std.testing.expectEqual(@as(usize, 1), info.arguments.len);
    try std.testing.expectEqualStrings("nope", info.arguments[0]);
    try std.testing.expectEqualStrings(
        api.WireGuardErrorCode.interfaceHasInvalidPrivateKey.raw(),
        info.sub_code.?,
    );
}

test "ABI importer preserves OpenVPN parse error codes" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var module_info: api.ParseErrorInfo = .{};
    defer module_info.deinit(allocator);
    try std.testing.expectError(
        error.Parsing,
        importer.importModule(
            allocator,
            invalid_openvpn_profile,
            core.ImportContext.init(&module_info, null),
        ),
    );
    try std.testing.expectEqualStrings(
        api.OpenVPNErrorCode.unsupportedCompression.raw(),
        module_info.sub_code.?,
    );

    var profile_info: api.ParseErrorInfo = .{};
    defer profile_info.deinit(allocator);
    try std.testing.expectError(
        error.Parsing,
        importer.importProfile(
            allocator,
            invalid_openvpn_profile,
            null,
            core.ImportContext.init(&profile_info, null),
        ),
    );
    try std.testing.expectEqualStrings(
        api.OpenVPNErrorCode.unsupportedCompression.raw(),
        profile_info.sub_code.?,
    );

    var passphrase_info: api.ParseErrorInfo = .{};
    defer passphrase_info.deinit(allocator);
    try std.testing.expectError(
        error.Parsing,
        importer.importModule(
            allocator,
            encrypted_openvpn_profile,
            core.ImportContext.init(&passphrase_info, null),
        ),
    );
    try std.testing.expectEqualStrings(
        api.OpenVPNErrorCode.passphraseRequired.raw(),
        passphrase_info.sub_code.?,
    );
    try std.testing.expect(passphrase_info.name == null);
    try std.testing.expect(passphrase_info.line == null);
    try std.testing.expectEqual(@as(usize, 0), passphrase_info.arguments.len);
}

test "ABI importer preserves parsing without a sub-code" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var info: api.ParseErrorInfo = .{};
    defer info.deinit(allocator);

    try std.testing.expectError(
        error.Parsing,
        importer.importProfile(
            allocator,
            "cipher",
            null,
            core.ImportContext.init(&info, null),
        ),
    );
    try std.testing.expect(info.sub_code == null);
}

test "profile import export returns normalized success and failure payloads" {
    try expectImportEnvelope(
        partout.partout_import_profile(valid_wireguard_profile, null, "Imported WireGuard", null),
        null,
        "name",
        "Imported WireGuard",
    );
    try expectImportEnvelope(
        partout.partout_import_profile(invalid_wireguard_profile, null, null, null),
        .parsing,
        null,
        null,
    );
    try expectImportEnvelope(
        partout.partout_import_profile(invalid_openvpn_profile, null, null, null),
        .parsing,
        null,
        null,
    );
    try expectImportEnvelope(
        partout.partout_import_profile(encrypted_openvpn_profile, null, null, null),
        .parsing,
        null,
        null,
    );
}

test "profile import ABI overrides IDs in raw and enveloped output" {
    const id = "12345678-1234-1234-1234-123456789abc";
    const replacement_id = "ABCDEF01-2345-6789-ABCD-EF0123456789";
    const raw = partout.partout_import_profile_raw(valid_wireguard_profile, id, "Imported WireGuard", null) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(raw));

    var profile = try api.Profile.parse(std.testing.allocator, std.mem.span(raw));
    defer profile.deinit(std.testing.allocator);
    try std.testing.expectEqualStrings(id, &profile.id);
    try std.testing.expectEqualStrings("Imported WireGuard", profile.name);
    try std.testing.expect(conn.activeConnectionModule(&profile) != null);

    try expectImportEnvelope(
        partout.partout_import_profile(valid_wireguard_profile, id, null, null),
        null,
        "id",
        id,
    );
    try expectImportEnvelope(partout.partout_import_profile(raw, replacement_id, null, null), null, "id", replacement_id);
    const overridden = partout.partout_import_profile_raw(raw, replacement_id, null, null) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(overridden));
    var overridden_profile = try api.Profile.parse(std.testing.allocator, std.mem.span(overridden));
    defer overridden_profile.deinit(std.testing.allocator);
    try std.testing.expectEqualStrings(replacement_id, &overridden_profile.id);
}

test "profile import ABI preserves generated and imported IDs without an override" {
    const raw = partout.partout_import_profile_raw(valid_wireguard_profile, null, null, null) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(raw));
    var profile = try api.Profile.parse(std.testing.allocator, std.mem.span(raw));
    defer profile.deinit(std.testing.allocator);
    try std.testing.expect(core.isGeneratedId(&profile.id));

    const preserved = partout.partout_import_profile_raw(raw, null, null, null) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(preserved));
    var preserved_profile = try api.Profile.parse(std.testing.allocator, std.mem.span(preserved));
    defer preserved_profile.deinit(std.testing.allocator);
    try std.testing.expectEqualStrings(&profile.id, &preserved_profile.id);
    try expectImportEnvelope(partout.partout_import_profile(raw, null, null, null), null, "id", &profile.id);
}

test "profile import ABI rejects invalid UUID overrides" {
    const invalid_ids = [_][:0]const u8{
        "",
        "not-a-uuid",
        "12345678-1234-1234-1234-123456789ab",
        "12345678_1234-1234-1234-123456789abc",
        "12345678-1234-1234-1234-123456789abg",
    };
    for (invalid_ids) |id| {
        try std.testing.expect(partout.partout_import_profile_raw(valid_wireguard_profile, id.ptr, null, null) == null);
        try expectImportEnvelope(
            partout.partout_import_profile(valid_wireguard_profile, id.ptr, null, null),
            .decoding,
            null,
            null,
        );
    }
}

test "raw profile import returns null on missing or invalid input" {
    try std.testing.expect(partout.partout_import_profile_raw(null, null, null, null) == null);
    for ([_][:0]const u8{ invalid_wireguard_profile, invalid_openvpn_profile, encrypted_openvpn_profile, "{}" }) |text| {
        try std.testing.expect(partout.partout_import_profile_raw(text.ptr, null, null, null) == null);
    }
}

test "profile import accepts optional module context" {
    const id = "01234567-89ab-cdef-0123-456789abcdef";
    const context = "{\"type\":\"WireGuard\"}";
    try expectImportEnvelope(partout.partout_import_profile(valid_wireguard_profile, id, "Context", context), null, "id", id);
    const raw = partout.partout_import_profile_raw(valid_wireguard_profile, id, "Context", context) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(raw));
    var profile = try api.Profile.parse(std.testing.allocator, std.mem.span(raw));
    defer profile.deinit(std.testing.allocator);
    try std.testing.expectEqualStrings(id, &profile.id);
    try expectImportEnvelope(partout.partout_import_profile(raw, null, null, context), null, "id", id);
}

test "profile import preserves OpenVPN context errors" {
    try expectImportEnvelope(
        partout.partout_import_profile(encrypted_openvpn_profile, null, null, "{\"type\":\"OpenVPN\"}"),
        .parsing,
        "subCode",
        "passphraseRequired",
    );
    try expectImportEnvelope(
        partout.partout_import_profile(encrypted_openvpn_profile, null, null, "{\"type\":\"OpenVPN\",\"passphrase\":\"wrong\"}"),
        .parsing,
        "subCode",
        "unableToDecrypt",
    );
    try std.testing.expect(partout.partout_import_profile_raw(
        encrypted_openvpn_profile,
        null,
        null,
        "{\"type\":\"OpenVPN\",\"passphrase\":\"wrong\"}",
    ) == null);
}

test "profile import preserves canonical JSON with a different context type" {
    const raw = partout.partout_import_profile_raw(valid_wireguard_profile, null, "Canonical", null) orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(raw));
    const with_context = partout.partout_import_profile_raw(raw, null, null, "{\"type\":\"OpenVPN\"}") orelse
        return error.TestUnexpectedResult;
    defer std.heap.c_allocator.free(std.mem.span(with_context));
    try std.testing.expectEqualStrings(std.mem.span(raw), std.mem.span(with_context));
}

test "profile import with context releases allocations on failure" {
    try std.testing.checkAllAllocationFailures(std.testing.allocator, importProfileWithContextAllocations, .{});
}

fn importProfileWithContextAllocations(allocator: std.mem.Allocator) !void {
    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var context = try api.ModuleImportContext.parse(allocator, "{\"type\":\"WireGuard\"}");
    defer context.deinit(allocator);
    var info: api.ParseErrorInfo = .{};
    defer info.deinit(allocator);
    var profile = try importer.decodeProfile(allocator, valid_wireguard_profile, "Context", &context, &info);
    defer profile.deinit(allocator);
}

test "profile import rejects malformed module context" {
    for ([_][:0]const u8{ "not JSON", "{}", "{\"type\":\"Unknown\"}" }) |context| {
        try expectImportEnvelope(partout.partout_import_profile(valid_wireguard_profile, null, null, context), .decoding, null, null);
        try std.testing.expect(partout.partout_import_profile_raw(valid_wireguard_profile, null, null, context) == null);
    }
}

test "raw module import returns TaggedModule JSON with optional context" {
    for ([_]?[*:0]const u8{ null, "{\"type\":\"WireGuard\"}" }) |context| {
        const raw = partout.partout_import_module_raw(valid_wireguard_profile, context) orelse
            return error.TestUnexpectedResult;
        defer std.heap.c_allocator.free(std.mem.span(raw));
        var module = try api.TaggedModule.parse(std.testing.allocator, std.mem.span(raw));
        defer module.deinit(std.testing.allocator);
        const exported = partout.partout_export_module(raw) orelse return error.TestUnexpectedResult;
        defer std.heap.c_allocator.free(std.mem.span(exported));
        try std.testing.expectEqualStrings(serialized_wireguard_profile, std.mem.span(exported));
    }
}

test "raw module import returns null on invalid input or context" {
    try std.testing.expect(partout.partout_import_module_raw(null, null) == null);
    for ([_][:0]const u8{ invalid_wireguard_profile, invalid_openvpn_profile, encrypted_openvpn_profile, "{}" }) |text| {
        try std.testing.expect(partout.partout_import_module_raw(text.ptr, null) == null);
    }
    for ([_][:0]const u8{ "not JSON", "{}", "{\"type\":\"OpenVPN\"}" }) |context| {
        try std.testing.expect(partout.partout_import_module_raw(valid_wireguard_profile, context.ptr) == null);
    }
}

test "module import export returns normalized success and failure payloads" {
    try expectImportEnvelope(
        partout.partout_import_module(valid_wireguard_profile, null),
        null,
        "type",
        "WireGuard",
    );
    try expectImportEnvelope(
        partout.partout_import_module(invalid_wireguard_profile, null),
        .parsing,
        null,
        null,
    );
    try expectImportEnvelope(
        partout.partout_import_module(invalid_openvpn_profile, null),
        .parsing,
        null,
        null,
    );
    try expectImportEnvelope(
        partout.partout_import_module(encrypted_openvpn_profile, null),
        .parsing,
        null,
        null,
    );
}

test "module export ABI returns native serialized text" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    const module_json = try importer.importModule(
        allocator,
        valid_wireguard_profile,
        core.ImportContext.init(null, null),
    );
    defer allocator.free(module_json);

    const exported_ptr = partout.partout_export_module(module_json.ptr) orelse
        return error.TestUnexpectedResult;
    const exported = std.mem.span(exported_ptr);
    defer std.heap.c_allocator.free(exported);

    try std.testing.expectEqualStrings(serialized_wireguard_profile, exported);
}

test "module export ABI rejects missing and invalid TaggedModule JSON" {
    try std.testing.expect(partout.partout_export_module(null) == null);
    try std.testing.expect(partout.partout_export_module("not JSON") == null);
}

test "WireGuard key ABI generates a valid key pair" {
    if (!source.wireguard_enabled) {
        try std.testing.expect(partout.partout_wireguard_genkey() == null);
        try std.testing.expect(partout.partout_wireguard_pubkey(
            "dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=",
        ) == null);
        return;
    }

    const generated_ptr = partout.partout_wireguard_genkey() orelse
        return error.TestUnexpectedResult;
    const generated = std.mem.span(generated_ptr);
    defer std.heap.c_allocator.free(generated);

    try std.testing.expectEqual(@as(usize, 44), generated.len);
    try std.testing.expect(api.WireGuardKey.parseRaw(generated) != null);

    const public_ptr = partout.partout_wireguard_pubkey(generated_ptr) orelse
        return error.TestUnexpectedResult;
    const public_key = std.mem.span(public_ptr);
    defer std.heap.c_allocator.free(public_key);

    try std.testing.expectEqual(@as(usize, 44), public_key.len);
    try std.testing.expect(api.WireGuardKey.parseRaw(public_key) != null);
}

test "WireGuard public-key ABI derives a known vector and rejects invalid input" {
    if (!source.wireguard_enabled) return;

    const public_key_ptr = partout.partout_wireguard_pubkey(
        "dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=",
    ) orelse return error.TestUnexpectedResult;
    const public_key = std.mem.span(public_key_ptr);
    defer std.heap.c_allocator.free(public_key);

    try std.testing.expectEqualStrings(
        "hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=",
        public_key,
    );
    try std.testing.expect(partout.partout_wireguard_pubkey(null) == null);
    try std.testing.expect(partout.partout_wireguard_pubkey("not base64") == null);
}

test "module import context selects the expected importer" {
    try expectImportEnvelope(
        partout.partout_import_module(
            valid_wireguard_profile,
            "{\"type\":\"WireGuard\"}",
        ),
        null,
        "type",
        "WireGuard",
    );
    try expectImportEnvelope(
        partout.partout_import_module(
            valid_wireguard_profile,
            "{\"type\":\"OpenVPN\"}",
        ),
        .unknownImportedModule,
        null,
        null,
    );
}

test "module import rejects malformed context JSON" {
    try expectImportEnvelope(
        partout.partout_import_module(valid_wireguard_profile, "{}"),
        .decoding,
        null,
        null,
    );
}

test "OpenVPN module import context forwards its passphrase" {
    const allocator = std.testing.allocator;

    var importer = try Importer.init(allocator);
    defer importer.deinit(allocator);
    var context = try api.ModuleImportContext.parse(
        allocator,
        "{\"type\":\"OpenVPN\",\"passphrase\":\"secret\"}",
    );
    defer context.deinit(allocator);
    var info: api.ParseErrorInfo = .{};
    defer info.deinit(allocator);

    try std.testing.expectError(
        error.Parsing,
        importer.importModuleWithContext(
            allocator,
            encrypted_openvpn_profile,
            &context,
            &info,
        ),
    );
    try std.testing.expectEqualStrings(
        api.OpenVPNErrorCode.unableToDecrypt.raw(),
        info.sub_code.?,
    );
}

fn expectImportEnvelope(
    c_result: ?[*:0]u8,
    expected_code: ?api.PartoutErrorCode,
    expected_payload_key: ?[]const u8,
    expected_payload_value: ?[]const u8,
) !void {
    const result_ptr = c_result orelse return error.TestUnexpectedResult;
    const result_json = std.mem.span(result_ptr);
    defer std.heap.c_allocator.free(result_json);

    var envelope = try api.ABIEnvelope.parse(std.testing.allocator, result_json);
    defer envelope.deinit(std.testing.allocator);
    try std.testing.expectEqual(expected_code, envelope.code);

    const expected_key = expected_payload_key orelse return;
    const expected_value = expected_payload_value orelse return error.TestUnexpectedResult;
    var parsed_payload = try core.util.parseJsonValue(
        std.testing.allocator,
        envelope.payload.?.bytes,
    );
    defer parsed_payload.deinit();
    const payload = parsed_payload.value.object;
    try std.testing.expectEqualStrings(
        expected_value,
        payload.get(expected_key).?.string,
    );
}

const valid_wireguard_profile =
    \\[Interface]
    \\PrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=
    \\Address = 10.0.0.2/32
    \\
    \\[Peer]
    \\PublicKey = muwialz9E36nXp9qgbGIxwMrH+5Ovr8d7cutH8JHdvE=
    \\AllowedIPs = 0.0.0.0/0
    \\Endpoint = wg.example.com:51820
;

const serialized_wireguard_profile =
    \\[Interface]
    \\PrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=
    \\Address = 10.0.0.2/32
    \\[Peer]
    \\PublicKey = muwialz9E36nXp9qgbGIxwMrH+5Ovr8d7cutH8JHdvE=
    \\AllowedIPs = 0.0.0.0/0
    \\Endpoint = wg.example.com:51820
;

const invalid_wireguard_profile =
    \\[Interface]
    \\PrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=
    \\[Peer]
    \\AllowedIPs = 0.0.0.0/0
;

const invalid_openvpn_profile = "compress lzo";

const encrypted_openvpn_profile =
    \\client
    \\<key>
    \\-----BEGIN PRIVATE KEY-----
    \\Proc-Type: 4,ENCRYPTED
    \\DEK-Info: AES-256-CBC,0123456789ABCDEF
    \\ciphertext
    \\-----END PRIVATE KEY-----
    \\</key>
;
