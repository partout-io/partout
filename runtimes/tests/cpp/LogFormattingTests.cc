// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/shared/Log.h>
#include <cassert>
#include <cstdio>

int main() {
    const auto file = std::filesystem::temp_directory_path() / "partout-format-log-test.log";
    Partout::Log::Configure(file);
    assert(std::string(Partout::Log::Sensitive("private-host")) == "<redacted>");
    assert(std::wstring(Partout::Log::Sensitive(L"private-adapter")) == L"<redacted>");
    Partout::Models::LogContext context{};
    context.category = "test";
    context.profileId = "abcdef12-1111-1111-1111-111111111111";
    Partout::Log::AppendNotice(context, "%s %d%%", "packet", 42);
    const auto line = Partout::Log::Live(0).back();
    assert(line.message == "packet 42%");
    assert(line.context == context);
    assert(line.level.value == Partout::Models::LogLevel::notice);
    const std::string long_message(8192, 'x');
    Partout::Log::AppendDebug("%s", long_message.c_str());
    assert(Partout::Log::Live(0).back().message == long_message);
    Partout::Log::AppendFault(std::string("literal %s"));
    assert(Partout::Log::Live(0).back().message == "literal %s");
    assert(Partout::Log::Live(0).back().level.value == Partout::Models::LogLevel::fault);
    Partout::Log::AppendInfo("endpoint=%s adapter=%ls", Partout::Log::Sensitive("private-host"),
        Partout::Log::Sensitive(L"private-adapter")
    );
    assert(Partout::Log::Live(0).back().message == "endpoint=<redacted> adapter=<redacted>");
    Partout::Log::Update({Partout::Models::LogLevel::debug}, true);
    Partout::Log::AppendInfo("endpoint=%s adapter=%ls", Partout::Log::Sensitive("private-host"),
        Partout::Log::Sensitive(L"private-adapter")
    );
    assert(Partout::Log::Live(0).back().message == "endpoint=private-host adapter=private-adapter");
    Partout::Log::Update({Partout::Models::LogLevel::debug}, false);
    Partout::Log::AppendInfo("cause=%s", Partout::Log::Sensitive("private-error"));
    assert(Partout::Log::Live(0).back().message == "cause=<redacted>");
    const auto count = Partout::Log::Live(0).size();
    Partout::Log::AppendError(nullptr);
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Update({Partout::Models::LogLevel::error}, false);
    Partout::Log::AppendDebug("filtered");
    assert(Partout::Log::Live(0).size() == count);
    Partout::Log::Flush();
    Partout::Log::PurgeLogs(file);
    puts("Logging tests passed");
}
