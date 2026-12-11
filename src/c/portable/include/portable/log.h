/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "file.h"

#define PP_LOG_REDACTED_VALUE "<redacted>"

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

/* Internal bridge to the core privacy setting. False before initialization. */
bool pp_log_private_data(void);

/* The caller exclusively owns the active log and its archives.
 * All file operations take a basename followed by its directory ("." for cwd).
 * Open/create the file for binary append, creating its parent directory.
 * Return the file size through size.
 * The unbuffered stream belongs to the caller; close it with pp_file_close(). */
FILE *_Nullable pp_log_open(const char *basename, const char *directory, uint64_t *size);

/* Append and flush one record. Failure may leave a partial or complete record;
 * retrying can duplicate bytes. No crash-durability guarantee is implied. */
bool pp_log_append(FILE *file, const uint8_t *record, size_t count);

/* Close any active stream before reset. Truncate the active file. */
bool pp_log_reset(const char *basename, const char *directory);

/* Close any active stream before rotation. Archives use the existing
 * <basename>.<Unix seconds>.<UUID> naming convention in directory. The caller supplies a
 * NUL-terminated canonical UUID string. */
bool pp_log_rotate(const char *basename, const char *directory, const char *uuid);

/* Best-effort retention of basename's regular-file archives in directory.
 * Zero disables retention. The active log and unrelated files are preserved. */
void pp_log_prune(const char *basename, const char *directory, uint64_t max_age_seconds);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
