// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout/shared/Export.h>
#include <partout/models/LogContext.h>
#include <partout/models/LogLine.h>
#include <partout/models/LogOptions.h>
#include <chrono>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace Partout::Log {
PARTOUT_RUNTIME_API Models::LogOptions DefaultOptions();
// Process-wide persistence. Callers format/redact messages and schedule flushing.
// Windows forwards processed messages to ETW. Configure flushes before replacing the queue.
PARTOUT_RUNTIME_API void Configure(
    const std::filesystem::path &file,
    const Models::LogOptions &options = DefaultOptions(),
    bool private_data = false
);
PARTOUT_RUNTIME_API void Update(Models::LogLevel level, bool private_data);
PARTOUT_RUNTIME_API Models::LogLevel MaxLevel();
PARTOUT_RUNTIME_API bool LogsPrivateData();

// Borrowed strings for printf-style arguments; evaluated against the current privacy setting.
PARTOUT_RUNTIME_API const char *Sensitive(const char *value);
PARTOUT_RUNTIME_API const wchar_t *Sensitive(const wchar_t *value);

PARTOUT_RUNTIME_API void Append(
    Models::LogLevel level,
    const std::optional<Models::LogContext> &context,
    const std::string &message
);
// Formatting failures and exceptions are discarded.
PARTOUT_RUNTIME_API void Append(
    Models::LogLevel level,
    const std::optional<Models::LogContext> &context,
    const char *format,
    ...
);

PARTOUT_RUNTIME_API std::vector<Models::LogLine> Live(
    std::int64_t since_ms,
    Models::LogLevel max_level = {Models::LogLevel::debug}
);
PARTOUT_RUNTIME_API void Flush();
PARTOUT_RUNTIME_API void Reset(const std::filesystem::path &file);
using FileEntry = std::pair<std::filesystem::file_time_type, std::filesystem::path>;
PARTOUT_RUNTIME_API std::vector<FileEntry> AvailableLogs(const std::filesystem::path &file);
PARTOUT_RUNTIME_API void PurgeLogs(
    const std::filesystem::path &file,
    std::optional<std::chrono::seconds> max_age = std::nullopt,
    bool including_current = true
);

template<typename... Args>
void AppendDebug(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::debug}, context, std::forward<Args>(args)...);
}

inline void AppendDebug(const std::string &message) {
    AppendDebug(std::nullopt, message);
}

template<typename... Args>
void AppendDebug(const char *format, Args&&... args) {
    AppendDebug(std::nullopt, format, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendInfo(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::info}, context, std::forward<Args>(args)...);
}

inline void AppendInfo(const std::string &message) {
    AppendInfo(std::nullopt, message);
}

template<typename... Args>
void AppendInfo(const char *format, Args&&... args) {
    AppendInfo(std::nullopt, format, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendNotice(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::notice}, context, std::forward<Args>(args)...);
}

inline void AppendNotice(const std::string &message) {
    AppendNotice(std::nullopt, message);
}

template<typename... Args>
void AppendNotice(const char *format, Args&&... args) {
    AppendNotice(std::nullopt, format, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendError(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::error}, context, std::forward<Args>(args)...);
}

inline void AppendError(const std::string &message) {
    AppendError(std::nullopt, message);
}

template<typename... Args>
void AppendError(const char *format, Args&&... args) {
    AppendError(std::nullopt, format, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendFault(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::fault}, context, std::forward<Args>(args)...);
}

inline void AppendFault(const std::string &message) {
    AppendFault(std::nullopt, message);
}

template<typename... Args>
void AppendFault(const char *format, Args&&... args) {
    AppendFault(std::nullopt, format, std::forward<Args>(args)...);
}
}
