// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Log.h>
#include <partout/PartoutError.h>
#include <cassert>
#include <fstream>
#include <iostream>

namespace Log = Partout::Log;
using Level = Partout::Models::LogLevel;

std::string Read(const std::filesystem::path &file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

int main() {
    const auto directory = std::filesystem::temp_directory_path() /
        ("partout-log-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto file = directory / "tunnel.log";
    auto options = Log::DefaultOptions();
    options.maxLevel = {Level::info};
    Log::Configure(file, options, true);
    Log::Append({Level::debug}, std::nullopt, "filtered");
    Partout::Models::LogContext context{};
    context.category = "test";
    context.profileId = "abcdef12-1111-1111-1111-111111111111";
    Log::Append({Level::info}, context, "café 日本語");
    auto lines = Log::Live(0);
    assert(lines.size() == 2 && lines.back().message == "café 日本語");
    assert(lines.back().context == context);
    Log::Flush();
    assert(Read(file).find("café 日本語") != std::string::npos);
    Log::Update({Level::debug}, true);
    assert(Log::Live(0).size() == 2);
    Log::Append({Level::debug}, std::nullopt, "debug");
    assert(Log::Live(0, {Level::info}).size() == 2);
    Log::Update({Level::debug}, false);
    assert(!Log::LogsPrivateData() && Log::MaxLevel().value == Level::debug);
    assert(Log::Live(0).empty() && Read(file).empty());
    Log::Append({Level::info}, std::nullopt, "previous session");
    Log::Flush();
    Log::Configure(file, options);
    assert(Read(file).find("previous session") != std::string::npos);
    Log::Reset(file);
    Log::Append({Level::info}, std::nullopt, "after reset");
    Log::Flush();
    assert(Read(file) == "after reset\n");

    const auto archive = directory / "tunnel.log.archive";
    std::filesystem::copy_file(file, archive);
    std::filesystem::last_write_time(archive, std::filesystem::last_write_time(file));
    assert(Log::AvailableLogs(file).size() == 2);
    Log::PurgeLogs(file, std::nullopt, false);
    assert(std::filesystem::exists(file) && !std::filesystem::exists(archive));
    Log::PurgeLogs(file);
    assert(!std::filesystem::exists(file));
    Log::Reset(file);
    assert(!std::filesystem::exists(file));
    // A failed flush must not block reconfiguration or retain the previous privacy policy.
    bool failed = false;
    try {
        Log::Configure(directory, options, true);
    } catch (const Partout::PartoutError &) {
        failed = true;
    }
    assert(failed && Log::LogsPrivateData());
    Log::Append({Level::info}, std::nullopt, "pending secret");
    Log::Configure(file, options, false);
    assert(!Log::LogsPrivateData());
    assert(Log::Live(0).size() == 1);
    assert(Read(file).find("pending secret") == std::string::npos);
    std::filesystem::remove_all(directory);
    std::cout << "Native logging, privacy updates and file operations passed\n";
}
