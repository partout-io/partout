// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once

// Generated models are statically linked into each consumer.
#define PARTOUT_API

// Exceptions crossing Mach-O images need shared RTTI, independently of method exports.
#if defined(__APPLE__)
#define PARTOUT_RUNTIME_TYPE __attribute__((type_visibility("default")))
#else
#define PARTOUT_RUNTIME_TYPE
#endif

#if !defined(_WIN32)
#define PARTOUT_RUNTIME_API __attribute__((visibility("default")))
#elif defined(PARTOUT_API_BUILD_DLL)
#define PARTOUT_RUNTIME_API __declspec(dllexport)
#elif defined(PARTOUT_API_USE_DLL)
#define PARTOUT_RUNTIME_API __declspec(dllimport)
#else
#define PARTOUT_RUNTIME_API
#endif
