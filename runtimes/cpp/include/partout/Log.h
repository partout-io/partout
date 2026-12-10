// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#pragma once
#include <partout/Export.h>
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
// No OS callback is installed. Configure attempts to flush the previous queue before replacing it.
PARTOUT_RUNTIME_API void Configure(
    const std::filesystem::path &file,
    const Models::LogOptions &options = DefaultOptions(),
    bool private_data = false
);
PARTOUT_RUNTIME_API void Update(Models::LogLevel level, bool private_data);
PARTOUT_RUNTIME_API Models::LogLevel MaxLevel();
PARTOUT_RUNTIME_API bool LogsPrivateData();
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
template<typename... Args>
void AppendDebug(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::debug}, context, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendInfo(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::info}, context, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendNotice(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::notice}, context, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendError(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::error}, context, std::forward<Args>(args)...);
}

template<typename... Args>
void AppendFault(const std::optional<Models::LogContext> &context, Args&&... args) {
    Append({Models::LogLevel::fault}, context, std::forward<Args>(args)...);
}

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
}
