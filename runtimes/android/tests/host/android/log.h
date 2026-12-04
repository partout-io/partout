// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

// Host-only substitute for Android logging; JNI itself is never mocked.
#pragma once
#define ANDROID_LOG_VERBOSE 2
#define ANDROID_LOG_DEBUG 3
#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_WARN 5
#define ANDROID_LOG_FATAL 7
int __android_log_print(int priority, const char *tag, const char *format, ...);
