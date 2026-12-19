# Does an outer WireGuard datagram return through TUN?

Use a debug build of the actual VPN process. A successful UDP send or a route
lookup alone cannot establish that the TUN received the packet. The Windows
loopback test in `tests/c/socket.zig` checks the preventive guard independently.

## Reproduce on the parent commit

1. Use a disposable test profile in callback WireGuard mode and an isolated
   network. Keep a working IPv4 peer. Give a second test peer a numeric IPv6
   endpoint you control, with a unique UDP port and no endpoint exclusion.
   Route that endpoint through the tunnel and assign an IPv6 address to TUN.
   Keep IPv6 enabled on Windows. The physical adapter should have IPv4 only.
2. In `Winsock::ConfigureSockets`, verify the **actual** link socket is
   AF_INET6 with IPV6_V6ONLY zero, a nonzero IPv4 interface index and a zero
   IPv6 index. A link-local IPv6 interface may still have an index. If both
   indices are present, this run does not exercise a partial binding.
3. After tunnel startup, send one small packet to an address in the second
   peer's AllowedIPs to trigger a handshake. In `pp_socket_write` break just
   before `sendto` for that peer's port. Record the UDP payload length and
   the first 32 bytes of `src` locally. Arm the TUN breakpoint before resuming.
4. Inspect the input to `Tun::Push` on WinRT or the packet returned by
   `WintunReceivePacket` in `read_tun` on Wintun. Check the outer destination
   address, UDP destination port, payload length and recorded bytes. For a
   plain IPv6 packet with next header 17, UDP payload starts at byte 48.
   For IPv4 use four times the low nibble of the first byte plus eight.
   Account for extension headers or discard fragmented samples.

A match confirms re-entry. Ordinary application traffic on TUN is expected
and does not count. If the send fails, record the Winsock error. If it succeeds
without a match, the result is inconclusive. Confirm the breakpoint sees a
known application packet before interpreting any negative result. Do not
publish packet contents.

## Repeat with the guard

The missing family's send should return WSAEAFNOSUPPORT before `sendto`.
Verify the original peer can still transfer traffic on the same socket.
Repeat with IPv4 and IPv6 exchanged, then with both families configured.
For WinRT, run inside the VPN plug-in so the sender has the same routing
context as the real link.
