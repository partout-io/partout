// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

const builtin = @import("builtin");
const std = @import("std");
const source = @import("source");
const ffi = source.ffi;
const io_c = ffi.io;
const io = source.net_io;

fn receiveC(socket: io_c.pp_socket, buf: []u8, source_address: ?*io.SocketAddress) !c_int {
    for (0..5000) |_| {
        const n = io_c.pp_socket_read(socket, buf.ptr, buf.len, source_address);
        if (n != io_c.PPIOErrorWouldBlock) return n;
        source.core.concurrency.sleepMs(1);
    }
    return error.Timeout;
}

test "C socket I/O selects addressing by socket mode" {
    inline for (.{ "127.0.0.1", "::1" }) |ip| {
        const server = io_c.pp_socket_open(ip, io_c.PPSocketProtoUDP, 0, &.{ .unconnected = true }) orelse return error.SocketFailed;
        defer io_c.pp_socket_free(server);
        var peer: io.SocketAddress = undefined;
        try std.testing.expect(io_c.pp_socket_get_address(server, &peer));
        const client = io_c.pp_socket_open(ip, io_c.PPSocketProtoUDP, peer.port, &.{ .timeout_ms = 1000 }) orelse return error.SocketFailed;
        defer io_c.pp_socket_free(client);
        var connected_peer: io.SocketAddress = undefined;
        try std.testing.expect(io_c.pp_socket_get_peer_address(client, &connected_peer));
        try std.testing.expectEqualDeep(peer, connected_peer);
        const invalid = std.mem.zeroes(io.SocketAddress);
        // A connected socket ignores even an invalid destination.
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_socket_write(client, "one", 3, &invalid));
        var buf: [32]u8 = undefined;
        var sender: io.SocketAddress = undefined;
        try std.testing.expectEqual(io_c.PPIOErrorWouldBlock, io_c.pp_socket_read(client, &buf, buf.len, null));
        try std.testing.expectEqual(@as(c_int, 3), try receiveC(server, &buf, &sender));
        try std.testing.expectEqualStrings("one", buf[0..3]);
        try std.testing.expectEqual(peer.family, sender.family);
        // Unconnected writes validate the destination.
        try std.testing.expectEqual(@as(c_int, -1), io_c.pp_socket_write(server, "x", 1, &invalid));
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_socket_write(server, "two", 3, &sender));
        var source_address = peer;
        try std.testing.expectEqual(@as(c_int, 3), try receiveC(client, &buf, &source_address));
        try std.testing.expectEqualStrings("two", buf[0..3]);
        try std.testing.expectEqualDeep(invalid, source_address);
        // Source capture preserves empty datagrams and truncation checks.
        try std.testing.expectEqual(@as(c_int, 0), io_c.pp_socket_write(server, "", 0, &peer));
        try std.testing.expectEqual(@as(c_int, 0), try receiveC(server, &buf, &sender));
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_socket_write(client, "big", 3, null));
        try std.testing.expectEqual(@as(c_int, -1), try receiveC(server, buf[0..1], &sender));
        try std.testing.expectEqual(@as(c_int, 2), io_c.pp_socket_write(client, "ok", 2, null));
        try std.testing.expectEqual(@as(c_int, 2), try receiveC(server, &buf, &sender));
        try std.testing.expectEqualStrings("ok", buf[0..2]);
    }
}

test "C unconnected socket validates endpoints and binds both families to one port" {
    const options = io_c.pp_socket_open_options{ .unconnected = true };
    try std.testing.expect(io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoTCP, 0, &options) == null);
    try std.testing.expect(io_c.pp_socket_open("localhost", io_c.PPSocketProtoUDP, 0, &options) == null);
    const v4 = io_c.pp_socket_open("0.0.0.0", io_c.PPSocketProtoUDP, 0, &options) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(v4);
    var address: io.SocketAddress = undefined;
    try std.testing.expect(io_c.pp_socket_get_address(v4, &address));
    const v6 = io_c.pp_socket_open("::", io_c.PPSocketProtoUDP, address.port, &options) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(v6);
    var address6: io.SocketAddress = undefined;
    try std.testing.expect(io_c.pp_socket_get_address(v6, &address6));
    try std.testing.expectEqual(address.port, address6.port);
    var buf: [1]u8 = undefined;
    try std.testing.expectEqual(io_c.PPIOErrorWouldBlock, io_c.pp_socket_read(v4, &buf, buf.len, &address));
    try std.testing.expectEqual(io_c.PPIOErrorWouldBlock, io_c.pp_socket_read(v6, &buf, buf.len, &address6));
}

test "C dual-stack UDP normalizes IPv4 sources and replies through one socket" {
    const options = io_c.pp_socket_open_options{ .unconnected = true, .dual_stack = true };
    try std.testing.expect(io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoUDP, 0, &options) == null);
    try std.testing.expect(io_c.pp_socket_open("::", io_c.PPSocketProtoUDP, 0, &.{ .dual_stack = true }) == null);
    const server = io_c.pp_socket_open("::", io_c.PPSocketProtoUDP, 0, &options) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(server);
    var bound: io.SocketAddress = undefined;
    try std.testing.expect(io_c.pp_socket_get_address(server, &bound));
    try std.testing.expectEqual(@as(u8, 6), bound.family);
    inline for (.{ "127.0.0.1", "::1" }, .{ 4, 6 }) |ip, family| {
        const client = io_c.pp_socket_open(ip, io_c.PPSocketProtoUDP, bound.port, &.{ .timeout_ms = 1000 }) orelse return error.SocketFailed;
        defer io_c.pp_socket_free(client);
        var client_address: io.SocketAddress = undefined;
        try std.testing.expect(io_c.pp_socket_get_address(client, &client_address));
        var buf: [32]u8 = undefined;
        var sender: io.SocketAddress = undefined;
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_socket_write(client, "one", 3, null));
        try std.testing.expectEqual(@as(c_int, 3), try receiveC(server, &buf, &sender));
        try std.testing.expectEqual(@as(u8, family), sender.family);
        try std.testing.expectEqualDeep(client_address, sender);
        try std.testing.expectEqualStrings("one", buf[0..3]);
        try std.testing.expectEqual(@as(c_int, 0), io_c.pp_socket_write(server, "", 0, &sender));
        try std.testing.expectEqual(@as(c_int, 0), try receiveC(client, &buf, null));
        try std.testing.expectEqual(@as(c_int, 3), io_c.pp_socket_write(client, "big", 3, null));
        try std.testing.expectEqual(@as(c_int, -1), try receiveC(server, buf[0..1], &sender));
        try std.testing.expectEqual(@as(c_int, 2), io_c.pp_socket_write(client, "ok", 2, null));
        try std.testing.expectEqual(@as(c_int, 2), try receiveC(server, &buf, &sender));
        try std.testing.expectEqualDeep(client_address, sender);
        try std.testing.expectEqualStrings("ok", buf[0..2]);
    }
}

test "Winsock UDP port unreachable drops one datagram without failing the shared link" {
    if (builtin.os.tag != .windows) return error.SkipZigTest;
    const Native = struct {
        extern "ws2_32" fn WSASetLastError(code: c_int) callconv(.winapi) void;
    };
    const classify = source.net_io.testing.datagramError;
    const previous = io_c.pp_socket_last_error_binding();
    defer Native.WSASetLastError(previous);
    Native.WSASetLastError(io_c.WSAECONNRESET);
    try std.testing.expect(classify(false) == error.DatagramDropped);
    Native.WSASetLastError(io_c.WSAENOTSOCK);
    try std.testing.expect(classify(false) == error.LibcFailure);
}

test "Winsock reports a refused TCP connection instead of timing out" {
    if (builtin.os.tag != .windows) return error.SkipZigTest;
    const ws = std.os.windows.ws2_32;
    const Native = struct {
        extern "ws2_32" fn socket(af: c_int, kind: c_int, protocol: c_int) callconv(.winapi) usize;
        extern "ws2_32" fn bind(fd: usize, address: *const ws.sockaddr.in, len: c_int) callconv(.winapi) c_int;
        extern "ws2_32" fn getsockname(fd: usize, address: *ws.sockaddr.in, len: *c_int) callconv(.winapi) c_int;
        extern "ws2_32" fn closesocket(fd: usize) callconv(.winapi) c_int;
    };
    // Reserve an ephemeral loopback port without listening. No other process can accept.
    try std.testing.expectEqual(@as(c_int, 0), io_c.pp_io_init());
    const fd = Native.socket(ws.AF.INET, ws.SOCK.STREAM, ws.IPPROTO.TCP);
    if (fd == std.math.maxInt(usize)) return error.SocketFailed;
    defer _ = Native.closesocket(fd);
    var address = ws.sockaddr.in{ .addr = std.mem.nativeToBig(u32, 0x7f000001), .port = 0 };
    var len: c_int = @sizeOf(ws.sockaddr.in);
    try std.testing.expectEqual(@as(c_int, 0), Native.bind(fd, &address, len));
    try std.testing.expectEqual(@as(c_int, 0), Native.getsockname(fd, &address, &len));
    const port = std.mem.bigToNative(u16, address.port);
    if (io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoTCP, port, &.{ .timeout_ms = 5000 })) |client| {
        io_c.pp_socket_free(client);
        return error.UnexpectedConnection;
    }
    try std.testing.expectEqual(@as(c_int, io_c.WSAECONNREFUSED), io_c.pp_socket_last_error_binding());
}

test "portable socket configuration receives the descriptor and optional reachability" {
    const Probe = struct {
        fd: ?io_c.pp_socket_fd = null,
        fn configure(raw: ?*anyopaque, fd: io_c.pp_socket_fd, info: [*c]const io_c.pp_reachability) callconv(.c) bool {
            const self: *@This() = @ptrCast(@alignCast(raw orelse return false));
            if (info == null or !info.*.reachable) return false;
            self.fd = fd;
            return true;
        }
    };
    var probe = Probe{};
    var options = io_c.pp_socket_open_options{ .unconnected = true, .configure = Probe.configure, .configure_ctx = &probe };
    try std.testing.expect(io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoUDP, 0, &options) == null);
    options.reachability = &.{ .reachable = true };
    const socket = io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoUDP, 0, &options) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(socket);
    try std.testing.expectEqual(io_c.pp_socket_get_fd(socket), probe.fd orelse return error.MissingDescriptor);
}

test "Windows dual-stack UDP never sends on an unpinned family after a partial bind" {
    if (builtin.os.tag != .windows) return error.SkipZigTest;
    const Native = struct {
        extern fn test_pin_loopback(ctx: ?*anyopaque, fd: io_c.pp_socket_fd, info: [*c]const io_c.pp_reachability) callconv(.c) bool;
    };
    const v4 = io_c.pp_socket_open("127.0.0.1", io_c.PPSocketProtoUDP, 0, &.{ .unconnected = true }) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(v4);
    const v6 = io_c.pp_socket_open("::1", io_c.PPSocketProtoUDP, 0, &.{ .unconnected = true }) orelse return error.SocketFailed;
    defer io_c.pp_socket_free(v6);
    var ipv4: io.SocketAddress = undefined;
    var ipv6: io.SocketAddress = undefined;
    try std.testing.expect(io_c.pp_socket_get_address(v4, &ipv4));
    try std.testing.expect(io_c.pp_socket_get_address(v6, &ipv6));
    var mapped = std.mem.zeroes(io.SocketAddress);
    mapped.family = 6;
    mapped.port = ipv4.port;
    mapped.address[10] = 0xff;
    mapped.address[11] = 0xff;
    @memcpy(mapped.address[12..], ipv4.address[0..4]);

    for ([_]c_uint{ 0, 1, 2, 3 }) |mask| {
        var pins = mask;
        const socket = io_c.pp_socket_open("::", io_c.PPSocketProtoUDP, 0, &.{
            .unconnected = true,
            .dual_stack = true,
            .configure = Native.test_pin_loopback,
            .configure_ctx = &pins,
        }) orelse return error.SocketFailed;
        defer io_c.pp_socket_free(socket);
        // Retry both peers after a drop to verify the shared socket remains usable.
        for ([_]io.SocketAddress{ ipv6, ipv4, mapped, ipv6, ipv4 }) |destination| {
            const is_v6 = std.meta.eql(destination, ipv6);
            const receiver = if (is_v6) v6 else v4;
            const size = io_c.pp_socket_write(socket, "x", 1, &destination);
            var buffer: [1]u8 = undefined;
            var sender: io.SocketAddress = undefined;
            if ((is_v6 and mask == 1) or (!is_v6 and mask == 2)) {
                const code = io_c.pp_socket_last_error_binding();
                const err = source.net_io_posix.testing.datagramError(true);
                try std.testing.expectEqual(@as(c_int, -1), size);
                try std.testing.expectEqual(@as(c_int, io_c.WSAEAFNOSUPPORT), code);
                try std.testing.expect(err == error.DatagramDropped);
                try std.testing.expectEqual(io_c.PPIOErrorWouldBlock, io_c.pp_socket_read(receiver, &buffer, 1, &sender));
                continue;
            }
            try std.testing.expectEqual(@as(c_int, 1), size);
            try std.testing.expectEqual(@as(c_int, 1), try receiveC(receiver, &buffer, &sender));
        }
    }
}
