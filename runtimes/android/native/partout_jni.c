/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "runtime.h"

#if defined(__ANDROID__)
#include <stdlib.h>
#include <android/log.h>
#include <partout.h>

#define PARTOUT_JNI_CB(e, c) PARTOUT_CB(abi_completion_proxy, abi_handler_create(e, c))
static void daemon_bindings_free(partout_daemon_bindings *b);

static void android_logger(void *ctx, int level, const partout_log_context *log_context, const char *message) {
    const char *tag = log_context && log_context->category ? log_context->category :
        (ctx ? (const char *)ctx : "Partout");
    int android_level = 0;
    switch (level) {
        case PartoutLogLevelDebug:
            android_level = ANDROID_LOG_VERBOSE;
            break;
        case PartoutLogLevelInfo:
            android_level = ANDROID_LOG_DEBUG;
            break;
        case PartoutLogLevelNotice:
            android_level = ANDROID_LOG_INFO;
            break;
        case PartoutLogLevelError:
            android_level = ANDROID_LOG_WARN;
            break;
        case PartoutLogLevelFault:
            android_level = ANDROID_LOG_FATAL;
            break;
    }
    __android_log_print(android_level, tag, "%s", message);
}

JNIEXPORT void JNICALL
Java_io_partout_PartoutRuntime_logInit(
        JNIEnv *env,
        jobject thiz,
        jstring tag,
        jint max_level,
        jboolean private_data,
        jstring format, jlong max_size, jlong max_age,
        jlong max_history_lines, jlong max_history_bytes, jlong max_pending_bytes
) {
    (void)thiz;
    partout_log_options args = { 0 };
    const char *jni_tag = (*env)->GetStringUTFChars(env, tag, NULL);
    char *c_tag = jni_tag ? pp_dup(jni_tag) : NULL;
    const char *c_format = (*env)->GetStringUTFChars(env, format, NULL);
    args.level = max_level;
    args.private_data = private_data;
    args.format = c_format;
    args.max_file_bytes = max_size;
    args.max_age_seconds = max_age;
    args.max_history_lines = max_history_lines;
    args.max_history_bytes = max_history_bytes;
    args.max_pending_bytes = max_pending_bytes;
    args.callback = android_logger;
    args.ctx = (void *)c_tag;
    partout_log_init(&args);
    if (c_format) (*env)->ReleaseStringUTFChars(env, format, c_format);
    if (jni_tag) (*env)->ReleaseStringUTFChars(env, tag, jni_tag);
    // XXX: The tag must outlive the call, so we agree on leaking
    // this tiny allocation once. It's acceptable compared to
    // ensuring a more complex lifetime, because there's no clear
    // partout_deinit() counterpart to deallocate the tag.
    // pp_free(c_tag);
}

JNIEXPORT void JNICALL
Java_io_partout_PartoutRuntime_logAppend(
        JNIEnv *env, jobject thiz, jint level, jstring profile_id, jstring category, jbyteArray message
) {
    (void)thiz;
    const char *id = profile_id ? (*env)->GetStringUTFChars(env, profile_id, NULL) : NULL;
    const char *tag = category ? (*env)->GetStringUTFChars(env, category, NULL) : NULL;
    jsize length = (*env)->GetArrayLength(env, message);
    char *text = pp_alloc((size_t)length + 1);
    if (text) {
        (*env)->GetByteArrayRegion(env, message, 0, length, (jbyte *)text);
        text[length] = 0;
        partout_log_context context = { .profile_id = id, .category = tag };
        partout_log_append(level, &context, text);
        pp_free(text);
    }
    if (id) (*env)->ReleaseStringUTFChars(env, profile_id, id);
    if (tag) (*env)->ReleaseStringUTFChars(env, category, tag);
}

JNIEXPORT jboolean JNICALL
Java_io_partout_PartoutRuntime_logUpdate(JNIEnv *env, jobject thiz, jint level, jboolean private_data) {
    (void)env;
    (void)thiz;
    return partout_log_update(level, private_data);
}

JNIEXPORT jboolean JNICALL
Java_io_partout_PartoutRuntime_logFlush(JNIEnv *env, jobject thiz, jstring path) {
    (void)thiz;
    const char *text = (*env)->GetStringUTFChars(env, path, NULL);
    if (!text) return JNI_FALSE;
    bool result = partout_log_flush(text);
    (*env)->ReleaseStringUTFChars(env, path, text);
    return result;
}

JNIEXPORT jbyteArray JNICALL
Java_io_partout_PartoutRuntime_logLive(JNIEnv *env, jobject thiz, jlong since_ms, jint max_level) {
    (void)thiz;
    char *text = partout_log_live(since_ms, max_level);
    if (!text) return NULL;
    jsize length = (jsize)strlen(text);
    jbyteArray result = (*env)->NewByteArray(env, length);
    if (result) (*env)->SetByteArrayRegion(env, result, 0, length, (const jbyte *)text);
    pp_free(text);
    return result;
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_version(JNIEnv *env, jobject thiz) {
    (void)thiz;
    jstring jmsg = (*env)->NewStringUTF(env, partout_version());
    return jmsg;
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_importProfile(
        JNIEnv *env,
        jobject thiz,
        jstring text,
        jstring name,
        jstring context
) {
    (void)thiz;
    jstring jni_json = NULL;
    char *json = NULL;
    const char *jni_name = NULL;
    const char *jni_context = NULL;
    const char *jni_text = (*env)->GetStringUTFChars(env, text, NULL);
    if (!jni_text) goto failure;
    jni_name = name ? (*env)->GetStringUTFChars(env, name, NULL) : NULL;
    if (name && !jni_name) goto failure;
    jni_context = context ? (*env)->GetStringUTFChars(env, context, NULL) : NULL;
    if (context && !jni_context) goto failure;
    json = partout_import_profile(jni_text, NULL, jni_name, jni_context);
    if (!json) goto failure;
    jni_json = (*env)->NewStringUTF(env, json);

failure:
    if (jni_text) (*env)->ReleaseStringUTFChars(env, text, jni_text);
    if (jni_name) (*env)->ReleaseStringUTFChars(env, name, jni_name);
    if (jni_context) (*env)->ReleaseStringUTFChars(env, context, jni_context);

    pp_free(json);
    return jni_json;
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_importModule(
        JNIEnv *env,
        jobject thiz,
        jstring text,
        jstring context
) {
    (void)thiz;
    jstring jni_json = NULL;
    char *json = NULL;
    const char *jni_context = NULL;
    const char *jni_text = (*env)->GetStringUTFChars(env, text, NULL);
    if (!jni_text) goto failure;
    jni_context = context ? (*env)->GetStringUTFChars(env, context, NULL) : NULL;
    if (context && !jni_context) goto failure;
    json = partout_import_module(jni_text, jni_context);
    if (!json) goto failure;
    jni_json = (*env)->NewStringUTF(env, json);

failure:
    if (jni_text) (*env)->ReleaseStringUTFChars(env, text, jni_text);
    if (jni_context) (*env)->ReleaseStringUTFChars(env, context, jni_context);

    pp_free(json);
    return jni_json;
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_exportModule(JNIEnv *env, jobject thiz, jstring module) {
    (void)thiz;
    const char *input = (*env)->GetStringUTFChars(env, module, NULL);
    if (!input) return NULL;
    char *output = partout_export_module(input);
    (*env)->ReleaseStringUTFChars(env, module, input);
    jstring result = output ? (*env)->NewStringUTF(env, output) : NULL;
    pp_free(output);
    return result;
}

static void throw_daemon_error(JNIEnv *env, jint result) {
    if ((*env)->ExceptionCheck(env)) return;
    jclass type = (*env)->FindClass(env, "io/partout/abi/PartoutException");
    if (!type) return;
    jmethodID init = (*env)->GetMethodID(env, type, "<init>", "(I)V");
    if (!init) return;
    jthrowable error = (*env)->NewObject(env, type, init, result);
    if (error) (*env)->Throw(env, error);
}

JNIEXPORT jlong JNICALL
Java_io_partout_PartoutRuntime_daemonStart(
        JNIEnv *env,
        jobject thiz,
        jstring profile,
        jstring cacheDir,
        jobject controller,
        jlong minDataCountDelta,
        jint cryptoBackend,
        jlong featureFlags
) {
    (void) thiz;
    partout_daemon daemon = NULL;
    jint result = PartoutCompletionCodeMemory;
    const char *jni_cache_dir = NULL;
    const char *jni_profile = (*env)->GetStringUTFChars(env, profile, NULL);
    if (!jni_profile) goto failure;
    jni_cache_dir = (*env)->GetStringUTFChars(env, cacheDir, NULL);
    if (!jni_cache_dir) goto failure;

    partout_daemon_bindings bindings = {0};
    bindings.controller = (*env)->NewGlobalRef(env, controller);
    if (!bindings.controller) goto failure;
    bindings.controller_functions = partout_android_controller_functions();
    bindings.release = daemon_bindings_free;

    partout_daemon_start_args args = {0};
    args.profile = jni_profile;
    args.options.cancels_unrecoverable = true;
    args.options.cache_dir = jni_cache_dir;
    args.options.min_data_count_delta = minDataCountDelta;
    args.options.crypto = cryptoBackend;
    args.options.feature_flags = (uint64_t) featureFlags;
    args.bindings = &bindings;
    result = partout_daemon_start(&daemon, &args);

failure:
    if (jni_profile) (*env)->ReleaseStringUTFChars(env, profile, jni_profile);
    if (jni_cache_dir) (*env)->ReleaseStringUTFChars(env, cacheDir, jni_cache_dir);
    if (result != PartoutCompletionCodeOK) {
        throw_daemon_error(env, result);
        return 0;
    }
    return (jlong)(intptr_t)daemon;
}

JNIEXPORT void JNICALL
Java_io_partout_PartoutRuntime_daemonHold(JNIEnv *env, jobject thiz, jlong handle) {
    (void)env;
    (void)thiz;
    const partout_daemon daemon = (partout_daemon)(intptr_t)handle;
    partout_daemon_hold(&daemon);
}

JNIEXPORT void JNICALL
Java_io_partout_PartoutRuntime_daemonStop(JNIEnv *env, jobject thiz, jlong handle) {
    (void)env;
    (void)thiz;
    partout_daemon daemon = (partout_daemon)(intptr_t)handle;
    partout_daemon_stop(&daemon);
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_wireGuardGenKey(JNIEnv *env, jobject thiz) {
    (void)thiz;
    char *output = partout_wireguard_genkey();
    jstring result = output ? (*env)->NewStringUTF(env, output) : NULL;
    pp_free(output);
    return result;
}

JNIEXPORT jstring JNICALL
Java_io_partout_PartoutRuntime_wireGuardPubKey(JNIEnv *env, jobject thiz, jstring key) {
    (void)thiz;
    const char *input = (*env)->GetStringUTFChars(env, key, NULL);
    if (!input) return NULL;
    char *output = partout_wireguard_pubkey(input);
    (*env)->ReleaseStringUTFChars(env, key, input);
    jstring result = output ? (*env)->NewStringUTF(env, output) : NULL;
    pp_free(output);
    return result;
}


void daemon_bindings_free(partout_daemon_bindings *b) {
    PP_JNI_ATTACH_OR_RETURN_VOID(env);
    if (b->controller) {
        (*env)->DeleteGlobalRef(env, b->controller);
        b->controller = NULL;
    }
    PP_JNI_DETACH(env);
}
#else
typedef int partout_jni_disabled;
#endif
