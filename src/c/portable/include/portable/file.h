/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once
#include "common.h"

#ifdef __clang__
#pragma clang assume_nonnull begin
#endif

/* Open a UTF-8 path as a C stream. The caller closes it with fclose(). */
FILE *_Nullable pp_file_open(const char *path, const char *mode);

/* Read a whole file into a string. */
char *_Nullable pp_file_read(const char *rel_path, const char *_Nullable parent);

/* Create a directory and any missing parents. Existing directories succeed. */
bool pp_file_create_directory(const char *path);

/* Return whether a path identifies a directory. */
bool pp_file_is_directory(const char *path);

/* Paths are UTF-8. Handles are exclusively owned by the caller. */
typedef struct pp_file pp_file;
typedef struct pp_file_iterator pp_file_iterator;

/* Open for writing, creating if absent without truncating existing contents. */
pp_file *_Nullable pp_file_create(const char *path);
void pp_file_close(pp_file *file);
bool pp_file_size(pp_file *file, uint64_t *size);
/* A failed write may have written a prefix. Retry at the same offset. */
bool pp_file_write_at(pp_file *file, const uint8_t *bytes, size_t count, uint64_t offset);
bool pp_file_truncate(pp_file *file, uint64_t size);
bool pp_file_rename(const char *source, const char *destination);
bool pp_file_delete(const char *path);

pp_file_iterator *_Nullable pp_file_iterate(const char *directory);
/* Returns 1 for an entry, 0 at end, -1 on error. Name is borrowed until next/close.
 * Modification time is in seconds since the Unix epoch. Symlinks are not files. */
int pp_file_next(pp_file_iterator *iterator, const char *_Nullable *_Nonnull name,
                 bool *is_file, int64_t *modified);
void pp_file_iterator_close(pp_file_iterator *iterator);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
