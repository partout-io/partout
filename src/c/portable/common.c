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

char *pp_file_read(const char *rel_path, const char *parent) {
    char *abs_path = NULL;
    FILE *file = NULL;
    char *buffer = NULL;

    /* Prepend parent if not NULL. */
    if (parent) {
        const int path_len = snprintf(NULL, 0, "%s/%s", parent, rel_path);
        if (path_len < 0) goto failure;
        abs_path = calloc(1, path_len + 1);
        if (!abs_path) goto failure;
        snprintf(abs_path, path_len + 1, "%s/%s", parent, rel_path);
    } else {
        abs_path = pp_dup(rel_path);
        if (!abs_path) goto failure;
    }

    /* Open file at absolute path. */
    file = pp_fopen(abs_path, "rb");
    if (!file) goto failure;
    pp_free(abs_path);
    abs_path = NULL;

    /* Compute file size. */
    if (fseek(file, 0, SEEK_END) != 0) goto failure;
    long size = ftell(file);
    if (size < 0) goto failure;
    rewind(file);

    /* Allocate buffer (+1 for '\0'). */
    size_t buffer_size = (size_t)size;
    if ((long)buffer_size != size) goto failure;
    if (buffer_size > SIZE_MAX - 1) goto failure;
    buffer = malloc(buffer_size + 1);
    if (!buffer) goto failure;
    size_t read_size = fread(buffer, 1, buffer_size, file);
    fclose(file);
    file = NULL;

    if (read_size != buffer_size) goto failure;
    buffer[buffer_size] = '\0';
    return buffer;
failure:
    if (buffer) pp_free(buffer);
    if (file) fclose(file);
    if (abs_path) pp_free(abs_path);
    return NULL;
}

bool pp_file_is_directory(const char *path) {
    if (!path || path[0] == '\0') return false;
#if PARTOUT_WINDOWS
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static bool pp_file_create_single_directory(const char *path) {
#if PARTOUT_WINDOWS
    if (CreateDirectoryA(path, NULL)) return true;
#else
    if (mkdir(path, 0755) == 0) return true;
#endif
    return pp_file_is_directory(path);
}

static bool pp_file_is_separator(char value) {
#if PARTOUT_WINDOWS
    return value == '/' || value == '\\';
#else
    return value == '/';
#endif
}

bool pp_file_create_directory(const char *path) {
    if (!path || path[0] == '\0') return false;
    /* Try the target first: its parent may be writable even when inspecting
     * ancestors is restricted (for example, in a Windows AppContainer). */
    if (pp_file_create_single_directory(path)) return true;

    const size_t path_length = strlen(path);
    char *mutable_path = malloc(path_length + 1);
    if (!mutable_path) return false;
    memcpy(mutable_path, path, path_length + 1);

    for (char *cursor = mutable_path; *cursor; ++cursor) {
        if (!pp_file_is_separator(*cursor)) continue;
        if (cursor == mutable_path || pp_file_is_separator(cursor[-1])) continue;
#if PARTOUT_WINDOWS
        /* Do not attempt to create the "C:" part of a drive path. */
        if (cursor == mutable_path + 2 && mutable_path[1] == ':') continue;
#endif
        const char separator = *cursor;
        *cursor = '\0';
        if (!pp_file_create_single_directory(mutable_path)) {
            pp_free(mutable_path);
            return false;
        }
        *cursor = separator;
    }

    const bool created = pp_file_create_single_directory(mutable_path);
    pp_free(mutable_path);
    return created;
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
