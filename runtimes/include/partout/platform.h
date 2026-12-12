/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include <partout.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sets platform controller bindings, preserving events; false leaves bindings unchanged.
 * Pass to daemon_start, which calls release even on startup failure. */
bool partout_daemon_bindings_set_platform(partout_daemon_bindings *bindings);

#ifdef __cplusplus
}
#endif
