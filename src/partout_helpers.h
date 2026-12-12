/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include <partout.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* Internal helpers shared by the core and static runtimes. */
#define PP_LOG_REDACTED_VALUE "<redacted>"

typedef enum {
    PPLogLevelFault = PartoutLogLevelFault,
    PPLogLevelError = PartoutLogLevelError,
    PPLogLevelNotice = PartoutLogLevelNotice,
    PPLogLevelInfo = PartoutLogLevelInfo,
    PPLogLevelDebug = PartoutLogLevelDebug
} pp_log_level;

static inline
void pp_clog(pp_log_level level, const char *message) {
    partout_log_append(level, NULL, message);
}

static inline
void *pp_alloc(size_t size) {
    void *memory = calloc(1, size);
    if (!memory) {
        /* Allocation can fail while the logger holds its mutex. */
        fputs("pp_alloc: out of memory\n", stderr);
        abort();
    }
    return memory;
}

static inline
void pp_free(void *ptr) {
    if (!ptr) return;
    free(ptr);
}

/* Header-local so controller libraries share formatting without a private DLL export. */
static inline
void pp_clog_v(pp_log_level level, const char *fmt, ...) {
#if !defined(_WIN32)
    const int saved_errno = errno;
#endif
    va_list args;
    va_start(args, fmt);
    const int formatted_len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (formatted_len < 0) {
#if !defined(_WIN32)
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
#if !defined(_WIN32)
    errno = saved_errno;
#endif
}
