/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "portable/file.h"
#if PARTOUT_WINDOWS
#include <Windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if PARTOUT_WINDOWS
/* Convert on the heap: Windows long paths must not consume thread stack. */
static wchar_t *pp_file_windows_string(const char *path) {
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

static wchar_t *pp_file_windows_path(const char *path) {
    wchar_t *input = pp_file_windows_string(path);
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
#endif

FILE *pp_file_open(const char *path, const char *mode) {
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path(path);
    wchar_t *wide_mode = pp_file_windows_string(mode);
    FILE *file = NULL;
    if (wide_path && wide_mode) (void)_wfopen_s(&file, wide_path, wide_mode);
    pp_free(wide_path);
    pp_free(wide_mode);
    return file;
#else
    return fopen(path, mode);
#endif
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

    file = pp_file_open(path, "rb");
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

bool pp_file_is_directory(const char *path) {
    if (!path || path[0] == '\0') return false;
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path(path);
    if (!wide_path) return false;
    const DWORD attributes = GetFileAttributesW(wide_path);
    pp_free(wide_path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static bool pp_file_create_single_directory(const char *path) {
#if PARTOUT_WINDOWS
    wchar_t *wide_path = pp_file_windows_path(path);
    if (!wide_path) return false;
    bool success = CreateDirectoryW(wide_path, NULL);
    if (!success) {
        const DWORD attributes = GetFileAttributesW(wide_path);
        success = attributes != INVALID_FILE_ATTRIBUTES &&
                  (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    pp_free(wide_path);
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

bool pp_file_create_directory(const char *path) {
    if (!path || path[0] == '\0') return false;
    /* Try the target first: its parent may be writable even when inspecting
     * ancestors is restricted (for example, in a Windows AppContainer). */
    if (pp_file_create_single_directory(path)) return true;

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

struct pp_file {
#if PARTOUT_WINDOWS
    HANDLE handle;
#else
    int fd;
#endif
};

pp_file *pp_file_create(const char *path) {
    pp_file *file = malloc(sizeof(*file));
    if (!file) return NULL;
#if PARTOUT_WINDOWS
    wchar_t *wide = pp_file_windows_path(path);
    if (!wide) {
        pp_free(file);
        return NULL;
    }
    file->handle = CreateFileW(wide, GENERIC_WRITE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    pp_free(wide);
    const bool success = file->handle != INVALID_HANDLE_VALUE;
#else
    file->fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
    const bool success = file->fd >= 0;
#endif
    if (!success) {
        pp_free(file);
        return NULL;
    }
    return file;
}

void pp_file_close(pp_file *file) {
#if PARTOUT_WINDOWS
    CloseHandle(file->handle);
#else
    close(file->fd);
#endif
    pp_free(file);
}

bool pp_file_size(pp_file *file, uint64_t *size) {
#if PARTOUT_WINDOWS
    LARGE_INTEGER value;
    if (!GetFileSizeEx(file->handle, &value) || value.QuadPart < 0) return false;
    *size = (uint64_t)value.QuadPart;
#else
    struct stat value;
    if (fstat(file->fd, &value) != 0 || value.st_size < 0) return false;
    *size = (uint64_t)value.st_size;
#endif
    return true;
}

bool pp_file_write_at(pp_file *file, const uint8_t *bytes, size_t count, uint64_t offset) {
    if (offset > INT64_MAX || count > (uint64_t)INT64_MAX - offset) return false;
#if PARTOUT_WINDOWS
    LARGE_INTEGER position;
    position.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(file->handle, position, NULL, FILE_BEGIN)) return false;
#endif
    while (count > 0) {
#if PARTOUT_WINDOWS
        const DWORD chunk = count > MAXDWORD ? MAXDWORD : (DWORD)count;
        DWORD written;
        if (!WriteFile(file->handle, bytes, chunk, &written, NULL) || written == 0) return false;
#else
        const size_t chunk = count > INT32_MAX ? INT32_MAX : count;
        const off_t position = (off_t)offset;
        if (position < 0 || (uint64_t)position != offset) return false;
        const ssize_t written = pwrite(file->fd, bytes, chunk, position);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
#endif
        bytes += written;
        count -= (size_t)written;
        offset += (uint64_t)written;
    }
    return true;
}

bool pp_file_truncate(pp_file *file, uint64_t size) {
    if (size > INT64_MAX) return false;
#if PARTOUT_WINDOWS
    LARGE_INTEGER position;
    position.QuadPart = (LONGLONG)size;
    return SetFilePointerEx(file->handle, position, NULL, FILE_BEGIN) && SetEndOfFile(file->handle);
#else
    const off_t length = (off_t)size;
    if (length < 0 || (uint64_t)length != size) return false;
    return ftruncate(file->fd, length) == 0;
#endif
}

bool pp_file_rename(const char *source, const char *destination) {
#if PARTOUT_WINDOWS
    wchar_t *from = pp_file_windows_path(source);
    wchar_t *to = pp_file_windows_path(destination);
    const bool success = from && to && MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING);
    pp_free(from);
    pp_free(to);
    return success;
#else
    return rename(source, destination) == 0;
#endif
}

bool pp_file_delete(const char *path) {
#if PARTOUT_WINDOWS
    wchar_t *wide = pp_file_windows_path(path);
    if (!wide) return false;
    const bool success = DeleteFileW(wide);
    pp_free(wide);
    return success;
#else
    return unlink(path) == 0;
#endif
}

struct pp_file_iterator {
#if PARTOUT_WINDOWS
    HANDLE handle;
    WIN32_FIND_DATAW entry;
    bool first;
    /* UTF-8 output for cFileName, including its terminating NUL. */
    char name[4 * MAX_PATH];
#else
    DIR *dir;
#endif
};

pp_file_iterator *pp_file_iterate(const char *directory) {
    pp_file_iterator *iterator = calloc(1, sizeof(*iterator));
    if (!iterator) return NULL;
#if PARTOUT_WINDOWS
    const size_t length = strlen(directory);
    char *pattern = malloc(length + 3);
    if (!pattern) {
        pp_free(iterator);
        return NULL;
    }
    memcpy(pattern, directory, length);
    memcpy(pattern + length, "/*", 3);
    wchar_t *wide = pp_file_windows_path(pattern);
    pp_free(pattern);
    if (!wide) {
        pp_free(iterator);
        return NULL;
    }
    iterator->handle = FindFirstFileW(wide, &iterator->entry);
    const DWORD error = GetLastError();
    pp_free(wide);
    iterator->first = true;
    const bool success = iterator->handle != INVALID_HANDLE_VALUE || error == ERROR_FILE_NOT_FOUND;
#else
    iterator->dir = opendir(directory);
    const bool success = iterator->dir != NULL;
#endif
    if (!success) {
        pp_free(iterator);
        return NULL;
    }
    return iterator;
}

int pp_file_next(pp_file_iterator *iterator, const char **name, bool *is_file, int64_t *modified) {
#if PARTOUT_WINDOWS
    if (iterator->handle == INVALID_HANDLE_VALUE) return 0;
    if (!iterator->first && !FindNextFileW(iterator->handle, &iterator->entry)) {
        return GetLastError() == ERROR_NO_MORE_FILES ? 0 : -1;
    }
    iterator->first = false;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, iterator->entry.cFileName, -1,
                            iterator->name, sizeof(iterator->name), NULL, NULL)) return -1;
    *name = iterator->name;
    *is_file = (iterator->entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    const uint64_t ticks = ((uint64_t)iterator->entry.ftLastWriteTime.dwHighDateTime << 32) |
        iterator->entry.ftLastWriteTime.dwLowDateTime;
    *modified = (int64_t)(ticks / 10000000) - INT64_C(11644473600);
#else
    errno = 0;
    struct dirent *entry = readdir(iterator->dir);
    if (!entry) return errno == 0 ? 0 : -1;
    *name = entry->d_name;
    struct stat status;
    if (fstatat(dirfd(iterator->dir), entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0) return -1;
    *is_file = S_ISREG(status.st_mode);
    *modified = (int64_t)status.st_mtime;
#endif
    return 1;
}

void pp_file_iterator_close(pp_file_iterator *iterator) {
#if PARTOUT_WINDOWS
    if (iterator->handle != INVALID_HANDLE_VALUE) FindClose(iterator->handle);
#else
    closedir(iterator->dir);
#endif
    pp_free(iterator);
}
