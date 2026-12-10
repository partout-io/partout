// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Log.h>
#include <cassert>
#include <cstdio>

int main() {
    const auto file = std::filesystem::temp_directory_path() / "partout-format-log-test.log";
    Partout::Log::Configure(file);
    Partout::Models::LogContext context{};
    context.category = "test";
    context.profileId = "abcdef12-1111-1111-1111-111111111111";
    Partout::Log::AppendNotice(context, "%s %d%%", "packet", 42);
    const auto line = Partout::Log::Live(0).back();
    assert(line.message == "packet 42%");
    assert(line.context == context);
    assert(line.level.value == Partout::Models::LogLevel::notice);
    const std::string long_message(8192, 'x');
    Partout::Log::AppendDebug(std::nullopt, "%s", long_message.c_str());
    assert(Partout::Log::Live(0).back().message == long_message);
    Partout::Log::AppendFault(std::nullopt, std::string("literal %s"));
    assert(Partout::Log::Live(0).back().message == "literal %s");
    assert(Partout::Log::Live(0).back().level.value == Partout::Models::LogLevel::fault);
    const auto count = Partout::Log::Live(0).size();
    Partout::Log::AppendError(std::nullopt, nullptr);
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Update({Partout::Models::LogLevel::error}, false);
    Partout::Log::AppendDebug(std::nullopt, "filtered");
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Flush();
    Partout::Log::PurgeLogs(file);
    puts("Logging tests passed");
}
