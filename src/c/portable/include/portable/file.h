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

/* UTF-8 paths. Streams are owned by the caller and closed with pp_file_close().
 * Uses standard fopen modes. preserve_contents is supported only with "wb":
 * create if missing, otherwise keep contents, without forcing append. */
FILE *_Nullable pp_file_open(const char *path, const char *mode, bool preserve_contents);
/* Close the stream, returning zero on success or EOF on failure.
 * The stream is invalid after this call, even on failure. */
int pp_file_close(FILE *file);
/* Remove a UTF-8 file path; return zero on success or nonzero on failure. */
int pp_file_remove(const char *path);
/* Write bytes at the current position; return the number written, possibly short.
 * Does not flush the stream. */
size_t pp_file_write(FILE *file, const uint8_t *bytes, size_t count);
/* Read a whole file into a NUL-terminated buffer; release with pp_free(). */
char *_Nullable pp_file_read(const char *rel_path, const char *_Nullable parent);
/* Create missing parent directories too; an existing directory is success. */
bool pp_file_create_directories(const char *path);

#if PARTOUT_WINDOWS
/* Convert UTF-8 to an absolute extended-length path; release with pp_file_windows_path_free(). */
wchar_t *_Nullable pp_file_windows_path_create(const char *path);
void pp_file_windows_path_free(wchar_t *_Nullable path);
#endif

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
