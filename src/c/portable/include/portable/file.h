/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "common.h"
#include <stddef.h>

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

/* UTF-8 paths. Streams are owned by the caller and closed with fclose(). */
FILE *_Nullable pp_file_open(const char *path, const char *mode);
/* Read a whole file into a NUL-terminated buffer; release with pp_free(). */
char *_Nullable pp_file_read(const char *rel_path, const char *_Nullable parent);
/* Create missing parent directories too; an existing directory is success. */
bool pp_file_create_directories(const char *path);

#if PARTOUT_WINDOWS
/* Convert FILETIME to Unix seconds. FILETIME counts 100-nanosecond ticks since
 * 1601-01-01 UTC; Unix starts 11,644,473,600 seconds later.
 * The argument is evaluated twice; pass a value without side effects. */
#define PP_WINDOWS_FILETIME_TO_UNIX_SECONDS(filetime) \
    ((int64_t)((((uint64_t)(filetime).dwHighDateTime << 32) | (uint64_t)(filetime).dwLowDateTime) / \
        UINT64_C(10000000)) - INT64_C(11644473600))

/* Convert UTF-8 to an absolute extended-length path; release with pp_file_windows_path_free(). */
wchar_t *_Nullable pp_file_windows_path_create(const char *path);
void pp_file_windows_path_free(wchar_t *_Nullable path);
#endif

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
