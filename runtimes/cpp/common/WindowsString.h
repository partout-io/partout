// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once

#include <winsock2.h>
#include <Windows.h>
#ifdef __cplusplus
extern "C" {
#endif
#include <portable/common.h>
#ifdef __cplusplus
}
#endif

/* Private runtime counterpart of the core's UTF-8 conversion helper. */
static inline wchar_t *WindowsStringCreate(const char *str) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, NULL, 0);
    if (count <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)count * sizeof(wchar_t));
    if (!wide) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, wide, count)) {
        pp_free(wide);
        return NULL;
    }
    return wide;
}
