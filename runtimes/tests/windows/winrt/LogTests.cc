// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "backend/Log.h"
#include <partout/Log.h>
#include <cassert>
#include <cstdio>

int main() {
    const auto file = std::filesystem::temp_directory_path() / "partout-winrt-log-test.log";
    Partout::Log::Configure(file);
    Partout::Log::Append(PartoutLogLevelNotice, "%s %d", "packet", 42);
    assert(Partout::Log::Live(0).back().message == "packet 42");
    const std::string long_message(8192, 'x');
    Partout::Log::Append(PartoutLogLevelDebug, "%s", long_message.c_str());
    assert(Partout::Log::Live(0).back().message == long_message);
    const auto count = Partout::Log::Live(0).size();
    Partout::Log::Append(PartoutLogLevelError, nullptr);
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Update({Partout::Models::LogLevel::error}, false);
    Partout::Log::Append(PartoutLogLevelDebug, "filtered");
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Flush();
    Partout::Log::PurgeLogs(file);
    puts("Logging tests passed");
}
