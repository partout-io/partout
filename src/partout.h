/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#ifndef PARTOUT_H
#define PARTOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Core intrinsic ABI. */

/* Returns the library version. The returned string must not be freed. */
const char *partout_version(void);

/* Operation result codes (e.g. daemon startup). */
typedef enum {
    PartoutCompletionCodeOK         = 0,
    PartoutCompletionCodeMemory     = -3,
    PartoutCompletionCodeArgs       = -2,
    PartoutCompletionCodeFailure    = -1
} partout_completion_code;

/* Logging configuration. */
typedef enum {
    PartoutLogLevelFault = 0,
    PartoutLogLevelError,
    PartoutLogLevelNotice,
    PartoutLogLevelInfo,
    PartoutLogLevelDebug
} partout_log_level;

/* Borrowed per-message metadata. Either string may be NULL. */
typedef struct partout_log_context {
    const char *profile_id;
    const char *category;
} partout_log_context;

/* Synchronous output callback; ctx is options.ctx. Arguments are borrowed.
 * Message is rendered without a newline. Do not call partout_log_append here. */
typedef void (*partout_logger_cb)(void *ctx, int level, const partout_log_context *context, const char *message);

typedef struct {
    /* Maximum accepted severity (PartoutLogLevel*). Invalid values use Debug. */
    int level;
    /* Controls redaction of sensitive data. Runtimes must redact partout_log_append
     * messages themselves. */
    bool private_data;
    /* Copied UTF-8 format; NULL uses "%m". No trailing newline.
     * Tokens: %t local HH:mm:ss, %u Unix ms, %l level, %c context, %m message. */
    const char *format;
    /* Zero uses the defaults: 5 MiB per file, 1000 history lines, 256 KiB history/pending. */
    uint64_t max_file_bytes;
    /* Archive/history retention; zero disables age pruning. Keeps the current file. */
    uint64_t max_age_seconds;
    uint64_t max_history_lines;
    uint64_t max_history_bytes;
    uint64_t max_pending_bytes;
    /* Optional callback for message post-processing. */
    partout_logger_cb callback;
    void *ctx;
} partout_log_options;

/* Initializes logging and its optional callback. Flush before reinitializing.
 * Keep options.ctx alive until its callbacks finish. */
void partout_log_init(const partout_log_options *options);

/* Appends caller-formatted/redacted text, filtered by level. Invalid levels are ignored.
 * Arguments are borrowed; message must be non-NULL and NUL-terminated.
 * NULL context inherits the current context; otherwise profile_id is a UUID or NULL (global). */
void partout_log_append(int level, const partout_log_context *context, const char *message);

/* Updates level and core privacy. Disabling privacy clears buffers/history and
 * truncates the active file; archives remain. Other updates preserve records.
 * Returns false for invalid state/level or truncation failure; on truncation
 * failure, settings and memory reset still apply. No retry. */
bool partout_log_update(int level, bool private_data);

/* Flushes to a process-exclusive path, creating parent directories as needed.
 * Archives use <path>.<Unix seconds>.<UUID>; list/delete them via filesystem APIs.
 * Retention uses modification time. Returns false on failure; unwritten records stay queued. */
bool partout_log_flush(const char *path);

/* Returns chronological LogLine JSON (OpenAPI), or NULL on failure/uninitialized.
 * since_ms is inclusive Unix ms; max_level is a PartoutLogLevel. Caller frees the result. */
char *partout_log_live(int64_t since_ms, int max_level);

/* Reports whether sensitive values may be logged. False before initialization. */
bool partout_log_private_data(void);

/* Imports return allocated ABIEnvelope JSON; raw variants return result JSON directly.
 * Caller frees the result; NULL means failure/no result. context_json is optional ModuleImportContext.
 * Profiles accept optional name/UUID overrides; NULL profile_id preserves the ID, invalid UUIDs fail. */
char *partout_import_profile(const char *text, const char *profile_id, const char *name, const char *context_json);
char *partout_import_profile_raw(const char *text, const char *profile_id, const char *name, const char *context_json);
char *partout_import_module(const char *text, const char *context_json);
char *partout_import_module_raw(const char *text, const char *context_json);

/* Serializes TaggedModule JSON to its native format, or returns NULL on failure.
 * The caller must free the returned string. */
char *partout_export_module(const char *module_json);

/* WireGuard keys are base64-encoded. Returns NULL on failure or if WireGuard
 * is unavailable. The caller must free returned strings. */
char *partout_wireguard_genkey(void);
char *partout_wireguard_pubkey(const char *key);

/* Runtime-dependent ABI. */

/* Consumers may implement the TUN and controller contracts below. This ABI
 * does not expose replacement hooks for socket transports or executors. */

/* Packet callback results: nonnegative byte count, or a negative error.
 * Other failures return -1 and preserve the platform's native last error. */
typedef enum {
    PartoutIOWouldBlock = -11,
    PartoutIONoBufs = -12,
    PartoutIONoSpace = -13
} partout_io_result;

/* Opaque TUN handle. */
typedef struct __partout_tun_struct *partout_tun;

/* Nonblocking packet I/O uses raw IP packets without platform headers. */
typedef struct {
    int (*read)(void *ctx, uint8_t *dst, size_t len);
    int (*write)(void *ctx, const uint8_t *src, size_t len);
    void (*close)(void *ctx);
    /* Readiness token in the representation required by the selected runtime. */
    intptr_t (*watch)(void *ctx);
#if defined(_WIN32)
    /* Physical interface indices in host order. Zero disables that family. */
    bool (*physical_interfaces)(void *ctx, uint32_t *ipv4, uint32_t *ipv6);
#endif
} partout_tun_callbacks;

#if defined(_WIN32)
typedef uintptr_t partout_socket_descriptor;

/* Wraps ctx with required, copied callbacks. Returns NULL on failure/unsupported.
 * Success transfers ownership: close(ctx) runs once on release; failure keeps ownership.
 * Keep callback code loaded until release. */
partout_tun partout_tun_wrap_callbacks(void *ctx, const partout_tun_callbacks *callbacks);

#else
typedef int partout_socket_descriptor;

/* Wraps a TUN fd, or returns NULL without taking ownership on failure.
 * If owned, closes it on release; otherwise the caller must keep it open. */
partout_tun partout_tun_wrap_fd(int fd, bool owned);
#endif

typedef struct {
    bool reachable;
#if defined(__ANDROID__)
    int64_t network_handle;
#elif defined(_WIN32)
    uint32_t interface_index; /* Physical interface for transport sockets, or zero if unavailable. */
#endif
} partout_reachability;

typedef struct {
    void *ctx;
    void (*on_reachability)(void *ctx, const partout_reachability *reachability);
    void (*on_better_path)(void *ctx);
} partout_controller_delegate;

typedef struct {
    /* Copy the delegate if needed after this call. NULL detaches it; stop and
     * drain delegate callbacks before returning from detach. */
    void (*set_delegate)(void *controller, const partout_controller_delegate *delegate);
    /* Transfers the returned TUN handle to the core, or returns NULL on failure. */
    partout_tun (*set_tunnel)(void *controller, const char *uuid, const char *info_json);
    void (*report_snapshot)(void *controller, const char *snapshot_json);
    void (*set_environment_value)(void *controller, const char *key, const char *value_json);
    void (*clear_tunnel)(void *controller, bool kill_switch);
    void (*cancel_tunnel)(void *controller, const char *error_code);
    bool (*configure_sockets)(void *controller, const partout_reachability *reachability,
                              const partout_socket_descriptor *sockets, size_t count);
} partout_controller_functions;

/* Optional daemon event callbacks. */
typedef struct {
    void *ctx;
    void (*set_connection_status)(void *ctx, const char *status);
    void (*set_data_count)(void *ctx, uint64_t received, uint64_t sent);
    void (*set_last_error_code)(void *ctx, const char *code);
    void (*remove)(void *ctx, const char *key);
} partout_daemon_events;

/* Copied bindings; keep referenced resources alive until release.
 * Callback arguments are borrowed. Exceptions must not cross the ABI. */
typedef struct __partout_daemon_bindings {
    void *controller;
    /* All controller callbacks are required. */
    partout_controller_functions controller_functions;
    partout_daemon_events events;
    /* Optional cleanup, called on startup failure or daemon destruction.
     * Releases referenced resources, not this struct. */
    void (*release)(struct __partout_daemon_bindings *);
} partout_daemon_bindings;

/* Core daemon ABI. */

/* Crypto backends. */
typedef enum {
    PartoutCryptoDefault,
    PartoutCryptoOpenSSL,
    PartoutCryptoMbedTLS,
    PartoutCryptoNative
} partout_crypto;

/* Deprecated DaemonFeatureFlag values, accepted for compatibility but ignored. */
#define PartoutDaemonFlagExperimentalDaemon (UINT64_C(1) << 0)
#define PartoutDaemonFlagExperimentalOpenVPN (UINT64_C(1) << 1)
#define PartoutDaemonFlagExperimentalWireGuard (UINT64_C(1) << 2)

/* Daemon options. */
typedef struct {
    bool starts_immediately;
    bool cancels_unrecoverable;
    /* Cache root. Defaults to the system temporary directory if NULL. */
    const char *cache_dir;
    uint64_t min_data_count_delta;
    partout_crypto crypto;
    /* DaemonFeatureFlag bit mask. Use zero; unknown bits are rejected. */
    uint64_t feature_flags;
} partout_daemon_options;

/* Daemon initialization. */
typedef struct {
    const char *profile;
    partout_daemon_options options;
    const partout_daemon_bindings *bindings;
} partout_daemon_start_args;

/* Each live daemon belongs to one profile ID. Daemons for distinct profile
 * IDs may run concurrently. The caller must enforce one live daemon per
 * profile ID and wait for stop to return before restarting that profile.
 * Initialize each handle to NULL and serialize lifecycle calls on it.
 * Start consumes the bindings even on failure. It returns immediately after
 * startup, leaving the handle unchanged on failure or if already occupied.
 * Hold borrows the handle. Stop clears it before teardown and releases the
 * bindings. Both are safe on NULL. Do not retain copies after stop. */
typedef struct partout_daemon_instance *partout_daemon;
int partout_daemon_start(partout_daemon *daemon, const partout_daemon_start_args *args);
void partout_daemon_hold(const partout_daemon *daemon);
void partout_daemon_stop(partout_daemon *daemon);

#ifdef __cplusplus
}
#endif

#endif
