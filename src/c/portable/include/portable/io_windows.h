/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#pragma once

static inline int pp_io_last_error(void) {
    return (int)GetLastError();
}

/* Convert on the heap: Windows long paths must not consume thread stack. */
static inline wchar_t *pp_windows_string(const char *path) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (count <= 0) return NULL;
    wchar_t *input = malloc((size_t)count * sizeof(wchar_t));
    if (!input) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, input, count)) {
        pp_free(input);
        return NULL;
    }
    return input;
}

static inline wchar_t *pp_windows_path(const char *path) {
    wchar_t *input = pp_windows_string(path);
    if (!input) return NULL;
    for (wchar_t *cursor = input; *cursor; ++cursor) {
        if (*cursor == L'/') *cursor = L'\\';
    }
    if (wcsncmp(input, L"\\\\?\\", 4) == 0) return input;
    const DWORD needed = GetFullPathNameW(input, 0, NULL, NULL);
    if (!needed) {
        pp_free(input);
        return NULL;
    }
    wchar_t *absolute = malloc(((size_t)needed + 8) * sizeof(wchar_t));
    if (!absolute) {
        pp_free(input);
        return NULL;
    }
    const DWORD length = GetFullPathNameW(input, needed, absolute + 8, NULL);
    pp_free(input);
    if (!length || length >= needed) {
        pp_free(absolute);
        return NULL;
    }
    if (absolute[8] == L'\\' && absolute[9] == L'\\') {
        memmove(absolute + 8, absolute + 10, ((size_t)length - 1) * sizeof(wchar_t));
        memcpy(absolute, L"\\\\?\\UNC\\", 8 * sizeof(wchar_t));
    } else {
        memmove(absolute + 4, absolute + 8, ((size_t)length + 1) * sizeof(wchar_t));
        memcpy(absolute, L"\\\\?\\", 4 * sizeof(wchar_t));
    }
    return absolute;
}
