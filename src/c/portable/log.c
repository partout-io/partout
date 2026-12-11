/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "portable/file.h"
#include "portable/log.h"
#include "portable/prng.h"
#include <ctype.h>
#if PARTOUT_WINDOWS
#include <Windows.h>
#include <io.h>
/* Convert FILETIME to Unix seconds. FILETIME counts 100-nanosecond ticks since
 * 1601-01-01 UTC; Unix starts 11,644,473,600 seconds later.
 * The argument is evaluated twice; pass a value without side effects. */
#define PP_FILE_WINDOWS_UNIX_TIME(filetime) \
    ((int64_t)((((uint64_t)(filetime).dwHighDateTime << 32) | (uint64_t)(filetime).dwLowDateTime) / \
        UINT64_C(10000000)) - INT64_C(11644473600))
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Keep the separator so directory + basename works for roots too. */
static char *pp_log_directory(const char *path) {
    size_t length = 0;
    for (size_t i = 0; path[i]; ++i) {
        if (path[i] == '/') length = i + 1;
#if PARTOUT_WINDOWS
        if (path[i] == '\\') length = i + 1;
#endif
    }
#if PARTOUT_WINDOWS
    if (!length && path[0] && path[1] == ':') length = 2;
#endif
    const char *directory = length ? path : "./";
    if (!length) length = 2;
    char *result = malloc(length + 1);
    if (!result) return NULL;
    memcpy(result, directory, length);
    result[length] = '\0';
    return result;
}

FILE *pp_log_open(const char *path, uint64_t *size) {
    if (!path[0]) return NULL;
    char *directory = pp_log_directory(path);
    if (!directory) return NULL;
    const bool created = pp_file_create_directories(directory);
    pp_free(directory);
    if (!created) return NULL;
    FILE *file = pp_file_open(path, "r+b");
    if (!file && errno == ENOENT) file = pp_file_open(path, "w+b");
    if (!file) return NULL;
    /* Do not retain unacknowledged bytes in a CRT buffer after a failed write. */
    if (setvbuf(file, NULL, _IONBF, 0) != 0) goto failure;
#if PARTOUT_WINDOWS
    if (_fseeki64(file, 0, SEEK_END) != 0) goto failure;
    const int64_t length = _ftelli64(file);
#else
    if (fseeko(file, 0, SEEK_END) != 0) goto failure;
    const off_t length = ftello(file);
#endif
    if (length < 0) goto failure;
    *size = (uint64_t)length;
    return file;
failure:
    fclose(file);
    return NULL;
}

bool pp_log_write(FILE *file, const uint8_t *record, size_t count, uint64_t *offset) {
    if (*offset > INT64_MAX || count > (uint64_t)INT64_MAX - *offset) return false;
    const uint64_t end = *offset + count;
    clearerr(file);
#if PARTOUT_WINDOWS
    if (_fseeki64(file, (int64_t)*offset, SEEK_SET) != 0) return false;
#else
    const off_t position = (off_t)*offset;
    if (position < 0 || (uint64_t)position != *offset || fseeko(file, position, SEEK_SET) != 0) return false;
#endif
    if (fwrite(record, 1, count, file) != count || fflush(file) != 0) return false;
#if PARTOUT_WINDOWS
    if (_chsize_s(_fileno(file), (int64_t)end) != 0) return false;
#else
    const off_t length = (off_t)end;
    if (length < 0 || (uint64_t)length != end || ftruncate(fileno(file), length) != 0) return false;
#endif
    *offset = end;
    return true;
}

bool pp_log_reset(const char *path) {
    FILE *file = pp_file_open(path, "wb");
    return file && fclose(file) == 0;
}

bool pp_log_rotate(const char *path) {
    uint8_t bytes[16];
    if (!pp_prng_do(bytes, sizeof(bytes))) return false;
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    const char hex[] = "0123456789ABCDEF";
    char uuid[37];
    size_t index = 0;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) uuid[index++] = '-';
        uuid[index++] = hex[bytes[i] >> 4];
        uuid[index++] = hex[bytes[i] & 0xf];
    }
    uuid[index] = '\0';
    const uint32_t timestamp = pp_time_unix_seconds();
    const int length = snprintf(NULL, 0, "%s.%u.%s", path, (unsigned)timestamp, uuid);
    if (length < 0) return false;
    char *archive = malloc((size_t)length + 1);
    if (!archive) return false;
    snprintf(archive, (size_t)length + 1, "%s.%u.%s", path, (unsigned)timestamp, uuid);
#if PARTOUT_WINDOWS
    wchar_t *from = pp_file_windows_path_create(path);
    wchar_t *to = pp_file_windows_path_create(archive);
    const bool success = from && to && MoveFileW(from, to);
    pp_file_windows_path_free(from);
    pp_file_windows_path_free(to);
#else
    const bool success = rename(path, archive) == 0;
#endif
    pp_free(archive);
    return success;
}

static bool pp_log_is_archive(const char *name, const char *basename) {
    const size_t length = strlen(basename);
    if (strncmp(name, basename, length) != 0 || name[length] != '.') return false;
    const char *timestamp = name + length + 1;
    const char *digits = timestamp;
    if (*digits == '-' || *digits == '+') ++digits;
    if (*digits < '0' || *digits > '9') return false;
    errno = 0;
    char *end;
    (void)strtoll(timestamp, &end, 10);
    if (errno == ERANGE || *end != '.') return false;
    const char *uuid = end + 1;
    if (strlen(uuid) != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (uuid[i] != '-') return false;
        } else if (!isxdigit((unsigned char)uuid[i])) return false;
    }
    return true;
}

static void pp_log_delete_archive(const char *directory, const char *name) {
    const size_t length = strlen(directory) + strlen(name) + 1;
    char *path = malloc(length);
    if (!path) return;
    snprintf(path, length, "%s%s", directory, name);
#if PARTOUT_WINDOWS
    wchar_t *wide = pp_file_windows_path_create(path);
    if (wide) DeleteFileW(wide);
    pp_file_windows_path_free(wide);
#else
    unlink(path);
#endif
    pp_free(path);
}

void pp_log_prune(const char *path, uint64_t max_age_seconds) {
    if (!max_age_seconds || max_age_seconds > INT64_MAX) return;
    const uint32_t now = pp_time_unix_seconds();
    if (!now) return;
    const int64_t cutoff = (int64_t)now - (int64_t)max_age_seconds;
    char *directory = pp_log_directory(path);
    if (!directory) return;
    const size_t prefix_length = strlen(directory);
    const char *basename = strcmp(directory, "./") == 0 && strncmp(path, "./", 2) != 0
        ? path : path + prefix_length;
    if (!basename[0]) {
        pp_free(directory);
        return;
    }
#if PARTOUT_WINDOWS
    char *pattern = malloc(prefix_length + 2);
    if (!pattern) {
        pp_free(directory);
        return;
    }
    snprintf(pattern, prefix_length + 2, "%s*", directory);
    wchar_t *wide = pp_file_windows_path_create(pattern);
    pp_free(pattern);
    if (!wide) {
        pp_free(directory);
        return;
    }
    WIN32_FIND_DATAW entry;
    HANDLE handle = FindFirstFileW(wide, &entry);
    pp_file_windows_path_free(wide);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const int64_t modified = PP_FILE_WINDOWS_UNIX_TIME(entry.ftLastWriteTime);
            if (modified >= cutoff) continue;
            char name[4 * MAX_PATH];
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry.cFileName, -1,
                                   name, sizeof(name), NULL, NULL) && pp_log_is_archive(name, basename)) {
                pp_log_delete_archive(directory, name);
            }
        } while (FindNextFileW(handle, &entry));
        FindClose(handle);
    }
#else
    DIR *dir = opendir(directory);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (!pp_log_is_archive(entry->d_name, basename)) continue;
            struct stat status;
            if (fstatat(dirfd(dir), entry->d_name, &status, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISREG(status.st_mode) && (int64_t)status.st_mtime < cutoff) {
                pp_log_delete_archive(directory, entry->d_name);
            }
        }
        closedir(dir);
    }
#endif
    pp_free(directory);
}
