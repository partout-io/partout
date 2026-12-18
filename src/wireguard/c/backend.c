/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include <stdio.h>
#include "portable/common.h"
#include "portable/lib.h"
#include "wireguard/backend.h"

#if PARTOUT_HAS_WIREGUARD_BACKEND

/* The Apple library is statically linked as a Swift package, except
 * when built as monolith in CMake. The library is dynamic everywhere
 * else.
 */
#include <wg_go/wg_go.h>

/* Serialize device ABI calls to protect the Go handle map. */
#if PARTOUT_WINDOWS
#include <windows.h>
static SRWLOCK device_mutex = SRWLOCK_INIT;
static void lock_devices(void) { AcquireSRWLockExclusive(&device_mutex); }
static void unlock_devices(void) { ReleaseSRWLockExclusive(&device_mutex); }
#else
#include <pthread.h>
static pthread_mutex_t device_mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock_devices(void) { pthread_mutex_lock(&device_mutex); }
static void unlock_devices(void) { pthread_mutex_unlock(&device_mutex); }
#endif

int pp_wg_init(void) {
    pp_clog_v(PPLogLevelInfo, "wg-go version: %s", pp_wg_version());
    return 0;
}

const char *pp_wg_version(void) {
    return wgVersion();
}

int pp_wg_turn_on(const char *settings, pp_wg_tun tun, pp_wg_logger_fn logger, const char *profile_id) {
    lock_devices();
    int handle = wgTurnOn(settings, tun, logger, profile_id);
    unlock_devices();
    return handle;
}

void pp_wg_turn_off(int handle) {
    lock_devices();
    wgTurnOff(handle);
    unlock_devices();
}

int64_t pp_wg_set_config(int handle, const char *settings) {
    lock_devices();
    int64_t result = wgSetConfig(handle, settings);
    unlock_devices();
    return result;
}

char *pp_wg_get_config(int handle) {
    lock_devices();
    char *config = wgGetConfig(handle);
    unlock_devices();
    return config;
}

void pp_wg_bump_sockets(int handle, bool sync) {
    lock_devices();
    if (sync) {
        wgBumpSocketsAndWait(handle);
    } else {
        wgBumpSockets(handle);
    }
    unlock_devices();
}

void pp_wg_tweak_mobile_roaming(int handle) {
    lock_devices();
    wgDisableSomeRoamingForBrokenMobileSemantics(handle);
    unlock_devices();
}

#if PARTOUT_ANDROID
int pp_wg_get_socket_v4(int handle) {
    lock_devices();
    int socket = wgGetSocketV4(handle);
    unlock_devices();
    return socket;
}

int pp_wg_get_socket_v6(int handle) {
    lock_devices();
    int socket = wgGetSocketV6(handle);
    unlock_devices();
    return socket;
}
#endif

void pp_wg_send_keepalives(int handle) {
    lock_devices();
    wgSendKeepalives(handle);
    unlock_devices();
}

#else

int pp_wg_init(void) {
    return -1;
}

const char *pp_wg_version(void) {
    return "mock";
}

int pp_wg_turn_on(const char *settings, pp_wg_tun tun, pp_wg_logger_fn logger, const char *profile_id) {
    (void)logger; (void)profile_id;
    (void)settings;
    (void)tun;
    return -1;
}

void pp_wg_turn_off(int handle) {
    (void)handle;
}

int64_t pp_wg_set_config(int handle, const char *settings) {
    (void)handle;
    (void)settings;
    return -1;
}

char *pp_wg_get_config(int handle) {
    (void)handle;
    return NULL;
}

void pp_wg_bump_sockets(int handle, bool sync) {
    (void)handle;
    (void)sync;
}

void pp_wg_tweak_mobile_roaming(int handle) {
    (void)handle;
}

#if PARTOUT_ANDROID
int pp_wg_get_socket_v4(int handle) {
    (void)handle;
    return -1;
}

int pp_wg_get_socket_v6(int handle) {
    (void)handle;
    return -1;
}
#endif

void pp_wg_send_keepalives(int handle) {
    (void)handle;
}

#endif
