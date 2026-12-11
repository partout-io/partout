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

/* Read a whole file into a string. */
char *_Nullable pp_file_read(const char *rel_path, const char *_Nullable parent);

/* Create a directory and any missing parents. Existing directories succeed. */
bool pp_file_create_directory(const char *path);

/* Return whether a path identifies a directory. */
bool pp_file_is_directory(const char *path);

#ifdef __clang__
#pragma clang assume_nonnull end
#endif
