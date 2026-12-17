// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Go copies this table and borrows the TUN and its read event until wgTurnOff.
 * Packet buffers are valid only for the duration of a synchronous call.
 * A read returns -11 (PartoutIOWouldBlock) when the queue is empty. */
typedef struct wg_active_io {
    void *tun;
    uintptr_t read_event;
    int (*read)(void *, uint8_t *, size_t);
    int (*write)(void *, const uint8_t *, size_t);
    bool (*physical_interfaces)(void *, uint32_t *, uint32_t *);
} wg_active_io;
