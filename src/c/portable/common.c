/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "portable/conditionals.h"

#if PARTOUT_WINDOWS
#include <WinSock2.h>
#include <Windows.h>
#endif

#include "portable/common.h"
#include <partout.h>
#if PARTOUT_WINDOWS
#include "portable/io_windows.h"
#else
#include "portable/io_posix.h"
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>

const int PPIOErrorWouldBlock   = PartoutIOWouldBlock;
const int PPIOErrorNoBufs       = PartoutIONoBufs;
const int PPIOErrorNoSpace      = PartoutIONoSpace;

char *pp_dup(const char *str) {
#if PARTOUT_WINDOWS
    char *ptr = _strdup(str);
#else
    char *ptr = strdup(str);
#endif
    if (!ptr) {
        pp_clog(PPLogLevelFault, "pp_dup: strdup() call failed");
        abort();
    }
    return ptr;
}

#if PARTOUT_WINDOWS
wchar_t *pp_windows_string_create(const char *str) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, NULL, 0);
    if (count <= 0) return NULL;
    wchar_t *wide = malloc((size_t)count * sizeof(wchar_t));
    if (!wide) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, wide, count)) {
        pp_free(wide);
        return NULL;
    }
    return wide;
}
#endif

bool pp_time_local_hms(int64_t seconds, char output[PP_TIME_LOCAL_HMS_LENGTH]) {
    const time_t timestamp = (time_t)seconds;
    struct tm local;
#if PARTOUT_WINDOWS
    if (localtime_s(&local, &timestamp) != 0) return false;
#else
    if (!localtime_r(&timestamp, &local)) return false;
#endif
    return strftime(output, PP_TIME_LOCAL_HMS_LENGTH, "%H:%M:%S", &local) == PP_TIME_LOCAL_HMS_LENGTH - 1;
}

uint32_t pp_time_unix_seconds(void) {
    const time_t seconds = time(NULL);
    if (seconds == (time_t)-1 || seconds <= 0) return 0;
    return (uint32_t)(uint64_t)seconds;
}

void pp_panic(const char *message) {
    fputs("partout panic: ", stderr);
    fputs(message, stderr);
    fputc('\n', stderr);
    fflush(stderr);
    abort();
}



#if PARTOUT_WINDOWS
int pp_fd_set_nonblocking(pp_fd fd, int *original_flags) {
    (void)fd;
    (void)original_flags;
    return 0;
}
#else
#include <fcntl.h>

int pp_fd_set_nonblocking(pp_fd fd, int *original_flags) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        pp_clog(PPLogLevelFault, "fcntl(): set, F_GETFL");
        return -1;
    }
    if (original_flags) {
        *original_flags = flags;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        pp_clog(PPLogLevelFault, "fcntl(): set, F_SETFL");
        return -1;
    }
    return 0;
}
#endif

#if PARTOUT_WINDOWS
static INIT_ONCE winsock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK initialize_winsock(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once;
    (void)context;
    WSADATA data;
    int *status = parameter;
    *status = WSAStartup(MAKEWORD(2, 2), &data);
    return *status == 0;
}

#endif

int pp_io_init(void) {
#if PARTOUT_WINDOWS
    int status = 0;
    if (!InitOnceExecuteOnce(&winsock_once, initialize_winsock, &status, NULL)) {
        return status ? status : WSASYSNOTREADY;
    }
#endif
    return 0;
}

int pp_io_last_error_binding(void) {
    return pp_io_last_error();
}
