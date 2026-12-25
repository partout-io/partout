// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <partout/platform.h>

static char *readfile(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    const long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    char *text = malloc((size_t)length + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }
    const size_t count = fread(text, 1, (size_t)length, file);
    const int read_error = ferror(file);
    fclose(file);
    if (count != (size_t)length || read_error) {
        free(text);
        return NULL;
    }
    text[count] = '\0';
    return text;
}

static void log_message(void *ctx, int level, const partout_log_context *log_context, const char *message)
{
    const char *profile_id = log_context ? log_context->profile_id : NULL;
    (void)ctx;
    const char *levels[] = { "FAULT", "ERROR", "NOTICE", "INFO", "DEBUG" };
    const char *label = level >= PartoutLogLevelFault && level <= PartoutLogLevelDebug
        ? levels[level] : "UNKNOWN";
    fprintf(stderr, "[%s] [%s] %s\n", label,
            profile_id ? profile_id : "global", message ? message : "");
}

static void on_connection_status(void *ctx, const char *status)
{
    (void)ctx;
    fprintf(stderr, "Connection status: %s\n", status ? status : "(none)");
}

static void on_last_error(void *ctx, const char *code)
{
    (void)ctx;
    fprintf(stderr, "Connection error: %s\n", code ? code : "(none)");
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: ./partout <profile.json|profile.ovpn|profile.conf> [mbedtls|openssl]\n");
        return EXIT_FAILURE;
    }
    const char *filename = argv[1];
#if defined(_WIN32) || defined(__APPLE__)
    partout_crypto crypto = PartoutCryptoNative;
#else
    partout_crypto crypto = PartoutCryptoDefault;
#endif
    if (argc == 3) {
        if (!strcmp(argv[2], "mbedtls")) {
            crypto = PartoutCryptoMbedTLS;
        } else if (!strcmp(argv[2], "openssl")) {
            crypto = PartoutCryptoOpenSSL;
        } else {
            fprintf(stderr, "Unknown crypto backend '%s'. Expected mbedtls or openssl.\n", argv[2]);
            return EXIT_FAILURE;
        }
    }

    const partout_log_options log_options = {
        .level = PartoutLogLevelDebug,
        .private_data = true,
        .callback = log_message
    };
    partout_log_init(&log_options);
    puts(partout_version());

    char *profile = readfile(filename);
    if (!profile) {
        fprintf(stderr, "Unable to read %s\n", filename);
        return EXIT_FAILURE;
    }

    const char *extension = strrchr(filename, '.');
    if (extension && (!strcmp(extension, ".ovpn") || !strcmp(extension, ".conf"))) {
        char *imported = partout_import_profile_raw(profile, NULL, filename, NULL);
        free(profile);
        if (!imported) return EXIT_FAILURE;
        profile = imported;
    }

    partout_daemon_bindings bindings = {0};
    const bool bindings_initialized = partout_daemon_bindings_set_platform(&bindings);
    if (!bindings_initialized) {
        free(profile);
        return EXIT_FAILURE;
    }
    bindings.events = (partout_daemon_events) {
        .set_connection_status = on_connection_status,
        .set_last_error_code = on_last_error
    };
    const partout_daemon_start_args args = {
        .profile = profile,
        .options = {
            .starts_immediately = true,
            .cancels_unrecoverable = true,
            .crypto = crypto
        },
        .bindings = &bindings
    };
    partout_daemon daemon = NULL;
    const int result = partout_daemon_start(&daemon, &args);
    free(profile);
    if (result != PartoutCompletionCodeOK) {
        fprintf(stderr, "Unable to start Partout: %d\n", result);
        return EXIT_FAILURE;
    }

    puts("Press Enter to disconnect.");
    getchar();
    partout_daemon_stop(&daemon);
    return 0;
}
