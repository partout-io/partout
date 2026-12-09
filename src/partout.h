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

/* Runtime output callback, invoked synchronously with severity and message.
 * ctx is options.ctx. context is optional; message uses options.format without a newline.
 * Context and strings are borrowed until the callback returns. Forward to the output API,
 * not back to partout_log_append (which would invoke this callback again). */
typedef void (*partout_logger_cb)(void *ctx, int level, const partout_log_context *context, const char *message);

typedef struct {
    /* Maximum accepted severity (PartoutLogLevel*). Invalid values use Debug. */
    int level;
    /* Controls redaction of sensitive data.
     * FIXME: ### Does not affect runtime messages passed to partout_log_append;
     * runtimes format and redact those before calling the ABI. */
    bool private_data;
    /* Optional UTF-8 line format, copied on init. Tokens: %t (local HH:mm:ss),
     * %u (Unix milliseconds), %l (level), %c ([GLOBAL] or [PROFILE8]), %m.
     * Unknown text is literal. Omit the trailing newline. NULL uses "%m".
     * Live records contain the same formatted text as persisted lines. */
    const char *format;
    /* Zero uses the defaults: 5 MiB per file, 1000 history lines, 256 KiB history/pending. */
    uint64_t max_file_bytes;
    uint64_t max_history_lines;
    uint64_t max_history_bytes;
    uint64_t max_pending_bytes;
    /* Optional archive age in seconds, copied during initialization.
     * NULL disables pruning; the current file is always preserved. */
    const uint64_t *max_age_seconds;
    partout_logger_cb callback;
    void *ctx;
} partout_log_options;

/* Initializes LocalLogger and registers the optional runtime callback.
 * Reinitialization discards buffered records; flush first to preserve them.
 * Keep options.ctx alive until callbacks using it have finished. */
void partout_log_init(const partout_log_options *options);

/* Accepts severity and text already formatted/redacted by the caller.
 * context and its strings are borrowed for this call. NULL uses the current Zig
 * profile context; a supplied context overrides it (NULL profile_id means global).
 * profile_id must be a UUID string. Context is retained in live-history records;
 * category does not change the persisted message format.
 * After options.level filtering, invokes options.callback if provided.
 * Accepted messages are also queued for local persistence. A full queue is
 * flushed synchronously if a file path has been established.
 * Invalid levels are ignored. message must be a non-NULL, NUL-terminated string
 * valid until this call returns; this function does not format or redact it. */
void partout_log_append(int level, const partout_log_context *context, const char *message);

/* Updates filtering and Zig redaction without replacing the callback or logger.
 * Level changes and enabling private_data preserve buffered records and history.
 * Disabling private_data clears both and truncates the active file, if a path
 * was established by a flush; archives are preserved. Runtime redaction settings
 * must be updated separately. In-flight formatting cannot repopulate persistence
 * with records from before the update; callbacks already in flight may finish.
 * Returns false for invalid levels or an uninitialized logger, without changes.
 * If truncation fails, returns false but applies the settings and clears memory;
 * the caller must treat this as a terminal reset failure. No retry is performed.
 * This call may perform file I/O and blocks log writers. */
bool partout_log_update(int level, bool private_data);

/* Filesystem contract: the runtime supplies the current file path. Archives
 * reside in the same directory as <filename>.<Unix seconds>.<UUID>.
 * Use filesystem modification time for display ordering and retention age.
 * Runtimes may list files and delete archives through filesystem APIs; tolerate
 * archives disappearing during rotation/pruning. Deleting or truncating the
 * current file is detected on the next flush; buffered records remain queued.
 * Use privacy-off updates to also discard buffered private records.
 *
 * Establishes the active path even with an empty queue, creating its file and
 * parent directories. Synchronously writes any queued records.
 * Rotation renames it to <path>.<Unix seconds>.<UUID>. The file and its archives
 * must be exclusive to this process. Archives expire by modification time
 * according to options.max_age_seconds configured in partout_log_init.
 * Returns false if logging is uninitialized or writing fails; unwritten records
 * remain queued for retry. This call performs file I/O and blocks log writers. */
bool partout_log_flush(const char *path);

/* Allocated JSON arrays; free() the result. NULL indicates failure (or an
 * uninitialized live logger). Strings are UTF-8. Live records are chronological:
 * LogLine objects (OpenAPI); context is omitted for global records. since_ms is inclusive
 * Unix milliseconds; max_level is a PartoutLogLevel. History survives flushing.
 * The message contains rendered text; stored history stays raw. */
char *partout_log_live(int64_t since_ms, int max_level);

/* Import functions return an ABIEnvelope JSON string containing a result or error.
 * The caller must free the returned string. NULL means no result was produced. */
/* Imports a profile with an optional name and UUID override. NULL profile_id
 * preserves the imported or generated ID. An invalid UUID returns an error envelope.
 * context_json is an optional ModuleImportContext for raw module input. */
char *partout_import_profile(const char *text, const char *profile_id, const char *name, const char *context_json);
/* Imports a profile with an optional name, returning profile JSON directly.
 * A non-NULL profile_id overrides the imported ID and must be a valid UUID.
 * NULL preserves the imported or generated ID. The caller must free the
 * returned string. NULL indicates failure, including an invalid profile_id.
 * context_json is an optional ModuleImportContext for raw module input. */
char *partout_import_profile_raw(const char *text, const char *profile_id, const char *name, const char *context_json);
/* Imports a module. context_json is an optional ModuleImportContext JSON string. */
char *partout_import_module(const char *text, const char *context_json);
/* Imports a module, returning TaggedModule JSON directly or NULL on failure.
 * context_json is optional. The caller must free the returned string. */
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
} partout_tun_callbacks;

#if defined(_WIN32)
typedef uintptr_t partout_socket_descriptor;

/* Wraps an existing device context; does not create a device.
 * All callbacks are required and copied. On success, close(ctx) is called
 * exactly once on release; on failure, ownership remains with the caller.
 * Callback code must remain loaded until release. Returns NULL if callback-based
 * TUN wrapping is unsupported by the selected runtime. */
partout_tun partout_tun_wrap_callbacks(void *ctx, const partout_tun_callbacks *callbacks);

#else
typedef int partout_socket_descriptor;

/* Wraps a native TUN descriptor, or returns NULL on failure.
 * If owned, the core takes ownership on success and closes it on release.
 * Otherwise, the caller must keep the descriptor open until TUN release.
 * Failure leaves the descriptor with the caller. */
partout_tun partout_tun_wrap_fd(int fd, bool owned);
#endif

typedef struct {
    bool reachable;
#if defined(__ANDROID__)
    int64_t network_handle;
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

/* Runtime callbacks and context. The core copies the bindings.
 * The runtime must keep controller/context resources alive until release.
 * Callback strings and arrays are borrowed for the duration of each call.
 * Callbacks must not propagate language exceptions across this boundary. */
typedef struct __partout_daemon_bindings {
    void *controller;
    /* All controller callbacks are required. */
    partout_controller_functions controller_functions;
    partout_daemon_events events;
    /* Optional cleanup, called on startup failure or daemon destruction.
     * Releases referenced resources, not this struct. */
    void (*release)(struct __partout_daemon_bindings *);
    /* Reserved for the bundled WinRT runtime; custom runtimes must leave NULL.
     * A WinRT core requires these capabilities, so custom bindings alone cannot
     * start it. See the internal ABI note below. */
    const struct partout_winrt_callbacks *winrt;
} partout_daemon_bindings;

/* Initializes default controller bindings, if provided by the selected runtime,
 * and preserves the caller's event callbacks. Pass bindings to daemon_start,
 * which owns release even on startup failure. Returns false without changing
 * bindings when the selected runtime does not provide default bindings. */
bool partout_daemon_bindings_set_platform(partout_daemon_bindings *bindings);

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
    bool is_daemon;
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

/* Daemon functions. */
int partout_daemon_start(const partout_daemon_start_args *args);
void partout_daemon_hold(void);
void partout_daemon_stop(void);

/* Internal ABI -- not a consumer extension point.
 *
 * The bundled WinRT runtime supplies this opaque transport/executor capability
 * table through daemon_bindings.winrt. Its definition is private and is not
 * installed with the SDK. Consumers must not construct or replace it. The
 * pointer remains in the bindings layout solely for core/runtime integration;
 * it does not expose a supported custom transport or executor API.
 */
typedef struct partout_winrt_callbacks partout_winrt_callbacks;

#ifdef __cplusplus
}
#endif

#endif
