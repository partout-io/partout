/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "file.h"

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

/* The caller exclusively owns the active log and its archives.
 * Open/create a log write-only and its parents without truncating, returning its size.
 * The unbuffered stream belongs to the caller; close it with pp_file_close(). */
FILE *_Nullable pp_log_open(const char *path, uint64_t *size);

/* Write one formatted record at the last acknowledged offset, remove any stale
 * tail, and advance offset only on success. A failure may leave partial bytes;
 * retry the same record/offset. No crash-durability guarantee is implied. */
bool pp_log_write(FILE *file, const uint8_t *record, size_t count, uint64_t *offset);

/* Close any active stream before rotation/reset. Archives use the existing
 * <path>.<Unix seconds>.<UUID> naming convention. */
bool pp_log_rotate(const char *path);
bool pp_log_reset(const char *path);

/* Best-effort retention of this log's regular-file archives only.
 * Zero disables retention. The active log and unrelated files are preserved. */
void pp_log_prune(const char *path, uint64_t max_age_seconds);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
