/* SPDX-FileCopyrightText: 2026 Davide De Rosa
 * SPDX-License-Identifier: GPL-3.0 */
#pragma once
#include <partout.h>

/* Numeric packet endpoint: family 4 or 6, host-endian port and scope_id. */
typedef struct {
    uint8_t address[16];
    uint32_t scope_id;
    uint16_t port;
    uint8_t family;
} partout_socket_address;

typedef enum {
    PartoutSocketProtoTCP,
    PartoutSocketProtoUDP
} partout_socket_proto;

typedef bool (*partout_socket_configure)(void *, partout_socket_descriptor, const partout_reachability *);

typedef struct {
    bool unconnected;
    bool dual_stack;
    int timeout_ms;
    const partout_reachability *reachability;
    partout_socket_configure configure;
    void *configure_ctx;
} partout_socket_open_options;
