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

#if !PARTOUT_WINDOWS
#include <sys/stat.h>
#endif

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

FILE *pp_fopen(const char *filename, const char *mode) {
#if PARTOUT_WINDOWS
    FILE *file = NULL;
    return fopen_s(&file, filename, mode) == 0 ? file : NULL;
#else
    return fopen(filename, mode);
#endif
}

bool pp_time_local_hms(int64_t seconds, char output[9]) {
    const time_t timestamp = (time_t)seconds;
    struct tm local;
#if PARTOUT_WINDOWS
    if (localtime_s(&local, &timestamp) != 0) return false;
#else
    if (!localtime_r(&timestamp, &local)) return false;
#endif
    return strftime(output, 9, "%H:%M:%S", &local) == 8;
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
