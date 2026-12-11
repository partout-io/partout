/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "conditionals.h"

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

/* Logging counterpart of Swift pp_log. */

typedef enum {
    PPLogLevelFault,
    PPLogLevelError,
    PPLogLevelNotice,
    PPLogLevelInfo,
    PPLogLevelDebug
} pp_log_level;

/* This callback forwards to the logger from partout_log_init(). */
// extern bool partout_log_enabled(void);
struct partout_log_context;
extern void partout_log_append(int level, const struct partout_log_context *_Nullable context, const char *message);

static inline
void pp_clog(pp_log_level level, const char *message) {
    partout_log_append(level, NULL, message);
}

/* Use inline rather than #define to make available to Swift. */

static inline
void pp_assert(bool condition) {
    assert(condition);
    (void)condition;
}

static inline
void *pp_alloc(size_t size) {
    void *memory = calloc(1, size);
    if (!memory) {
        pp_clog(PPLogLevelFault, "pp_alloc: malloc() call failed");
        abort();
    }
    return memory;
}

static inline
void pp_free(void *_Nullable ptr) {
    if (!ptr) return;
    free(ptr);
}

/* Header-local so controller libraries share formatting without a private DLL export. */
static inline
void pp_clog_v(pp_log_level level, const char *fmt, ...) {
#if !PARTOUT_WINDOWS
    const int saved_errno = errno;
#endif
    va_list args;
    va_start(args, fmt);
    const int formatted_len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (formatted_len < 0) {
#if !PARTOUT_WINDOWS
        errno = saved_errno;
#endif
        return;
    }
    const size_t msg_len = (size_t)formatted_len + 1;
    char *msg = (char *)pp_alloc(msg_len);
    va_start(args, fmt);
    vsnprintf(msg, msg_len, fmt, args);
    va_end(args);
    partout_log_append(level, NULL, msg);
    pp_free(msg);
#if !PARTOUT_WINDOWS
    errno = saved_errno;
#endif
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
/* Convert FILETIME to Unix seconds. FILETIME counts 100-nanosecond ticks since
 * 1601-01-01 UTC; Unix starts 11,644,473,600 seconds later.
 * The argument is evaluated twice; pass a value without side effects. */
#define PP_WINDOWS_FILETIME_TO_UNIX_SECONDS(filetime) \
    ((int64_t)((((uint64_t)(filetime).dwHighDateTime << 32) | (uint64_t)(filetime).dwLowDateTime) / \
        UINT64_C(10000000)) - INT64_C(11644473600))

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
