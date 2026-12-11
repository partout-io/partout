/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "portable/file.h"
#include <fcntl.h>
#include <sys/stat.h>
#if PARTOUT_WINDOWS
#include <Windows.h>
#include <io.h>
#include <pathcch.h>
#include <share.h>
#else
#include <unistd.h>
#endif

#if PARTOUT_WINDOWS
/* Return an absolute extended-length path; release with pp_file_windows_path_free(). */
wchar_t *pp_file_windows_path_create(const char *path) {
    wchar_t *input = pp_windows_string_create(path);
    if (!input) return NULL;
    for (wchar_t *cursor = input; *cursor; ++cursor) {
        if (*cursor == L'/') *cursor = L'\\';
    }
    wchar_t *absolute = _wfullpath(NULL, input, 0);
    pp_free(input);
    if (!absolute) return NULL;
    wchar_t *canonical = NULL;
    const HRESULT result = PathAllocCanonicalize(absolute,
        PATHCCH_ENSURE_IS_EXTENDED_LENGTH_PATH, &canonical);
    pp_free(absolute);
    if (FAILED(result)) return NULL;
    return canonical;
}

void pp_file_windows_path_free(wchar_t *path) {
    LocalFree(path);
}
#endif

FILE *pp_file_open(const char *path, const char *mode, bool preserve_contents) {
    /* fdopen does not truncate; omit append mode to allow positional writes. */
    if (preserve_contents) {
        if (strcmp(mode, "wb") != 0) {
            errno = EINVAL;
            return NULL;
        }
#if PARTOUT_WINDOWS
        wchar_t *wide_path = pp_file_windows_path_create(path);
        if (!wide_path) return NULL;
        int fd = -1;
        const errno_t error = _wsopen_s(&fd, wide_path,
            _O_WRONLY | _O_CREAT | _O_BINARY | _O_NOINHERIT,
            _SH_DENYNO, _S_IREAD | _S_IWRITE);
        pp_file_windows_path_free(wide_path);
        if (error != 0) return NULL;
        FILE *file = _fdopen(fd, "wb");
        if (!file) _close(fd);
#else
        const int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (fd < 0) return NULL;
        FILE *file = fdopen(fd, "wb");
        if (!file) close(fd);
#endif
        return file;
    }
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path_create(path);
    wchar_t *wide_mode = pp_windows_string_create(mode);
    FILE *file = NULL;
    if (wide_path && wide_mode) (void)_wfopen_s(&file, wide_path, wide_mode);
    pp_file_windows_path_free(wide_path);
    pp_free(wide_mode);
    return file;
#else
    return fopen(path, mode);
#endif
}

int pp_file_close(FILE *file) {
    return fclose(file);
}

int pp_file_remove(const char *path) {
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path_create(path);
    if (!wide_path) return -1;
    const int result = _wremove(wide_path);
    pp_file_windows_path_free(wide_path);
    return result;
#else
    return remove(path);
#endif
}

size_t pp_file_write(FILE *file, const uint8_t *bytes, size_t count) {
    return fwrite(bytes, 1, count, file);
}

char *pp_file_read(const char *rel_path, const char *parent) {
    const char *path = rel_path;
    char *joined_path = NULL;
    FILE *file = NULL;
    char *buffer = NULL;

    /* Prepend parent if not NULL. */
    if (parent) {
        const int path_len = snprintf(NULL, 0, "%s/%s", parent, rel_path);
        if (path_len < 0) goto failure;
        joined_path = malloc((size_t)path_len + 1);
        if (!joined_path) goto failure;
        snprintf(joined_path, (size_t)path_len + 1, "%s/%s", parent, rel_path);
        path = joined_path;
    }

    file = pp_file_open(path, "rb", false);
    if (!file) goto failure;
    pp_free(joined_path);
    joined_path = NULL;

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
    pp_free(buffer);
    if (file) fclose(file);
    pp_free(joined_path);
    return NULL;
}

static bool pp_file_is_directory(const char *path) {
    if (!path || path[0] == '\0') return false;
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path_create(path);
    if (!wide_path) return false;
    const DWORD attributes = GetFileAttributesW(wide_path);
    pp_file_windows_path_free(wide_path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static bool pp_file_create_directory(const char *path) {
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path_create(path);
    if (!wide_path) return false;
    bool success = CreateDirectoryW(wide_path, NULL);
    if (!success) {
        const DWORD attributes = GetFileAttributesW(wide_path);
        success = attributes != INVALID_FILE_ATTRIBUTES &&
                  (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    pp_file_windows_path_free(wide_path);
    return success;
#else
    if (mkdir(path, 0755) == 0) return true;
    return pp_file_is_directory(path);
#endif
}

static bool pp_file_is_separator(char value) {
#if PARTOUT_WINDOWS
    return value == '/' || value == '\\';
#else
    return value == '/';
#endif
}

bool pp_file_create_directories(const char *path) {
    if (!path || path[0] == '\0') return false;
    /* Try the target first: its parent may be writable even when inspecting
     * ancestors is restricted (for example, in a Windows AppContainer). */
    if (pp_file_create_directory(path)) return true;

    const size_t path_length = strlen(path);
    char *mutable_path = malloc(path_length + 1);
    if (!mutable_path) return false;
    memcpy(mutable_path, path, path_length + 1);

    /* Find an existing ancestor first, so UNC server/share roots are never
     * treated as directories to create. Restore each separator as we go. */
    size_t ancestor = path_length;
    while (ancestor > 0) {
        --ancestor;
        if (!pp_file_is_separator(mutable_path[ancestor])) continue;
        const char separator = mutable_path[ancestor];
        mutable_path[ancestor] = '\0';
        const bool exists = pp_file_is_directory(mutable_path);
        mutable_path[ancestor] = separator;
        if (exists || ancestor == 0) break;
    }
    for (char *cursor = mutable_path + ancestor; *cursor; ++cursor) {
        if (!pp_file_is_separator(*cursor)) continue;
        if (cursor == mutable_path || pp_file_is_separator(cursor[-1])) continue;
#if PARTOUT_WINDOWS
        /* Do not attempt to create the "C:" part of a drive path. */
        if (cursor == mutable_path + 2 && mutable_path[1] == ':') continue;
#endif
        const char separator = *cursor;
        *cursor = '\0';
        if (!pp_file_create_directory(mutable_path)) {
            pp_free(mutable_path);
            return false;
        }
        *cursor = separator;
    }

    const bool created = pp_file_create_directory(mutable_path);
    pp_free(mutable_path);
    return created;
}
