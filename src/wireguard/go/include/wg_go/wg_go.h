/* SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2018-2023 WireGuard LLC. All Rights Reserved.
 */

#pragma once

#include <sys/types.h>
#include <stdint.h>

/* The profile UUID is copied at startup; callback strings are borrowed. */
typedef void(*logger_fn_t)(const char *profile_id, int level, const char *msg);
#ifdef _WIN32
#include "active_io.h"
extern int wgTurnOn(const char *settings, const wg_active_io *io, logger_fn_t logger, const char *profile_id);
#else
extern int wgTurnOn(const char *settings, int32_t tun_fd, logger_fn_t logger, const char *profile_id);
#endif
#ifdef __ANDROID__
extern int wgGetSocketV4(int handle);
extern int wgGetSocketV6(int handle);
#endif
extern void wgTurnOff(int handle);
extern int64_t wgSetConfig(int handle, const char *settings);
/* Returned config is caller-owned and must be freed with free(). */
extern char *wgGetConfig(int handle);
extern void wgBumpSockets(int handle);
extern void wgBumpSocketsAndWait(int handle);
extern void wgDisableSomeRoamingForBrokenMobileSemantics(int handle);
extern void wgSendKeepalives(int handle);
extern const char *wgVersion(void);
