/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "conditionals.h"
#include <partout_helpers.h>

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

/* Use inline rather than #define to make available to Swift. */

static inline
void pp_assert(bool condition) {
    assert(condition);
    (void)condition;
}

static inline
void pp_zero(void *ptr, size_t count) {
#ifdef bzero
    bzero(ptr, count);
#else
    memset(ptr, 0, count);
#endif
}

char *pp_dup(const char *str);

#if PARTOUT_WINDOWS
/* Convert UTF-8 to a heap-allocated UTF-16 string; release with pp_free(). */
wchar_t *_Nullable pp_windows_string_create(const char *str);
#endif

/* Return seconds since the Unix epoch, or zero if unavailable. */
uint32_t pp_time_unix_seconds(void);
/* Buffer length for local HH:mm:ss, including the terminating NUL. */
#define PP_TIME_LOCAL_HMS_LENGTH 9
/* Writes PP_TIME_LOCAL_HMS_LENGTH bytes on success. */
bool pp_time_local_hms(int64_t seconds, char * _Nonnull output);

/* Report a fatal Zig error without pulling in Zig's default I/O backend. */
void pp_panic(const char *message);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif

/* Syscalls. */

extern const int PPIOErrorWouldBlock;
extern const int PPIOErrorNoBufs;
extern const int PPIOErrorNoSpace;

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

#if PARTOUT_WINDOWS

/* ABI-compatible with the Windows SDK HANDLE and SOCKET definitions. */
typedef void *_Nonnull pp_fd;
typedef uintptr_t pp_socket_fd;

static inline pp_fd pp_fd_invalid(void) {
    return ((pp_fd)(void *)0);
}

/* Reject both NULL and INVALID_HANDLE_VALUE. */
static inline bool pp_fd_is_valid(pp_fd fd) {
    return fd && (intptr_t)fd != -1;
}

#else

typedef int pp_fd;
typedef pp_fd pp_socket_fd;

static inline pp_fd pp_fd_invalid(void) {
    return -1;
}

static inline bool pp_fd_is_valid(pp_fd fd) {
    return fd != -1;
}

#endif

/* No-op on Windows; original_flags is left unchanged. */
int pp_fd_set_nonblocking(pp_fd fd, int *_Nullable original_flags);

/* Initialize platform I/O for the lifetime of the core.
 * Returns zero on success or a platform error code on failure. */
int pp_io_init(void);

int pp_io_last_error_binding(void);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
