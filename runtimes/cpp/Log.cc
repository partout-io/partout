// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Log.h>
#include <partout/PartoutError.h>
#include <partout.h>
#include <portable/common.h>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>

namespace {
std::mutex log_mutex;
std::string log_path;
Partout::Models::LogLevel log_level{Partout::Models::LogLevel::debug};
bool logs_private_data = false;

int RawLevel(Partout::Models::LogLevel level) {
    switch (level.value) {
    case Partout::Models::LogLevel::fault: return PartoutLogLevelFault;
    case Partout::Models::LogLevel::error: return PartoutLogLevelError;
    case Partout::Models::LogLevel::notice: return PartoutLogLevelNotice;
    case Partout::Models::LogLevel::info: return PartoutLogLevelInfo;
    case Partout::Models::LogLevel::debug: return PartoutLogLevelDebug;
    default: throw Partout::PartoutError({Partout::Models::PartoutErrorCode::invalidValue});
    }
}

void WriteMessage(partout_log_level level, const char *format, va_list args) noexcept {
    if (!format) return;
    va_list copy;
    va_copy(copy, args);
    const int size = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    if (size < 0) return;

    try {
        std::vector<char> message(static_cast<size_t>(size) + 1);
        if (std::vsnprintf(message.data(), message.size(), format, args) != size) return;
        partout_log_append(level, nullptr, message.data());
    } catch (...) {
        // Diagnostics must not propagate exceptions to the caller.
    }
}

void FlushLocked() {
    if (!log_path.empty() && !partout_log_flush(log_path.c_str())) {
        throw Partout::PartoutError({Partout::Models::PartoutErrorCode::ioFailure});
    }
}
}

namespace Partout::Log {
Models::LogOptions DefaultOptions() {
    return {"%m", {Models::LogLevel::debug}, 0, 0, 5000, 262144, 262144};
}

void Configure(const std::filesystem::path &file, const Models::LogOptions &options, bool private_data) {
    if (file.empty() || options.maxSize < 0 || options.maxAge < 0 || options.maxHistoryLines < 0 ||
        options.maxHistoryBytes < 0 || options.maxPendingBytes < 0) {
        throw PartoutError({Models::PartoutErrorCode::invalidValue});
    }
    partout_log_options args{};
    args.level = RawLevel(options.maxLevel);
    args.private_data = private_data;
    args.format = options.format.c_str();
    args.max_file_bytes = options.maxSize;
    args.max_age_seconds = options.maxAge;
    args.max_history_lines = options.maxHistoryLines;
    args.max_history_bytes = options.maxHistoryBytes;
    args.max_pending_bytes = options.maxPendingBytes;
    const auto encoded_path = file.u8string();
    std::string path(encoded_path.begin(), encoded_path.end());
    std::lock_guard lock(log_mutex);
    // A failed previous flush must not prevent applying the new privacy settings.
    if (!log_path.empty()) partout_log_flush(log_path.c_str());
    partout_log_init(&args);
    log_path = std::move(path);
    log_level = options.maxLevel;
    logs_private_data = private_data;
    FlushLocked();
}

void Update(Models::LogLevel level, bool private_data) {
    const auto raw = RawLevel(level);
    std::lock_guard lock(log_mutex);
    if (log_level == level && logs_private_data == private_data) return;
    log_level = level;
    logs_private_data = private_data;
    if (!partout_log_update(raw, private_data)) throw PartoutError({Models::PartoutErrorCode::ioFailure});
}

Models::LogLevel MaxLevel() {
    std::lock_guard lock(log_mutex);
    return log_level;
}

bool LogsPrivateData() {
    std::lock_guard lock(log_mutex);
    return logs_private_data;
}

void Append(Models::LogLevel level, const std::optional<Models::LogContext> &context, const std::string &message) {
    partout_log_context value{};
    if (context) {
        value.profile_id = context->profileId ? context->profileId->c_str() : nullptr;
        value.category = context->category ? context->category->c_str() : nullptr;
    }
    partout_log_append(RawLevel(level), context ? &value : nullptr, message.c_str());
}

void Append(partout_log_level level, const char *format, ...) {
    va_list args;
    va_start(args, format);
    WriteMessage(level, format, args);
    va_end(args);
}

std::vector<Models::LogLine> Live(std::int64_t since_ms, Models::LogLevel max_level) {
    std::unique_ptr<char, decltype(&pp_free)> text(partout_log_live(since_ms, RawLevel(max_level)), &pp_free);
    if (!text) throw PartoutError({Models::PartoutErrorCode::decoding});
    try {
        return Json::Parse(text.get()).Get<std::vector<Models::LogLine>>();
    } catch (...) {
        throw PartoutError::FromCurrentException({Models::PartoutErrorCode::decoding});
    }
}

void Flush() {
    std::lock_guard lock(log_mutex);
    FlushLocked();
}

void Reset(const std::filesystem::path &file) {
    if (!std::filesystem::exists(file)) return;
    std::ofstream stream(file, std::ios::trunc | std::ios::binary);
    if (!stream) throw PartoutError({Models::PartoutErrorCode::ioFailure});
}

std::vector<FileEntry> AvailableLogs(const std::filesystem::path &file) {
    std::vector<FileEntry> result;
    std::error_code error;
    const auto parent = std::filesystem::absolute(file).parent_path();
    const auto prefix = file.filename().native();
    for (const auto &entry : std::filesystem::directory_iterator(parent, error)) {
        if (entry.is_regular_file() && entry.path().filename().native().find(prefix) == 0) {
            result.emplace_back(entry.last_write_time(), entry.path());
        }
    }
    return result;
}

void PurgeLogs(const std::filesystem::path &file, std::optional<std::chrono::seconds> max_age, bool including_current) {
    const auto current = std::filesystem::absolute(file).lexically_normal();
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto &entry : AvailableLogs(file)) {
        if (!including_current && entry.second.lexically_normal() == current) continue;
        if (max_age && now - entry.first <= *max_age) continue;
        std::error_code error;
        std::filesystem::remove(entry.second, error);
    }
}
}
