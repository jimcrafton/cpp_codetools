// DebugController (the testharness's debug front end), driven without a window.
#include "../extension/NativeEditControls/DebugController.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace CodeToolsVsix;

namespace {

std::uint32_t lineOf(const std::string& marker) {
    std::ifstream in(DEBUG_FIXTURE_SOURCE);
    std::string text;
    std::uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

} // namespace

TEST(DebugController, ListProcessesFindsSelfAndFilters) {
    const std::uint32_t me = ::GetCurrentProcessId();
    auto all = DebugController::listProcesses();
    EXPECT_TRUE(std::any_of(all.begin(), all.end(), [&](const auto& p) { return p.pid == me; }));
    auto none = DebugController::listProcesses("no-such-process-xyz");
    EXPECT_TRUE(none.empty());
    auto self = DebugController::listProcesses("CPPDEBUG_TESTS");   // case-insensitive
    EXPECT_TRUE(std::any_of(self.begin(), self.end(), [&](const auto& p) { return p.pid == me; }));
}

TEST(DebugController, AttachThenDetachLeavesTargetRunning) {
    std::string cmd = std::string("\"") + DEBUG_FIXTURE_EXE + "\" spin";
    STARTUPINFOA si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    ASSERT_TRUE(::CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    {
        DebugController c;
        ASSERT_TRUE(c.attach(pi.dwProcessId, std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path().string()).ok);
        EXPECT_EQ(c.session().waitForStop().state, dbg::SessionState::Paused);
        EXPECT_TRUE(c.active());
        ASSERT_TRUE(c.detach().ok);
        EXPECT_FALSE(c.active());
    }
    EXPECT_EQ(::WaitForSingleObject(pi.hProcess, 300), (DWORD)WAIT_TIMEOUT);
    ::TerminateProcess(pi.hProcess, 0);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
}

TEST(DebugController, BreakpointToggleReportsStopAndLocals) {
    DebugController c;
    const std::filesystem::path source = DEBUG_FIXTURE_SOURCE;
    const std::uint32_t line = lineOf("MARK_SUM");
    ASSERT_NE(line, 0u);

    ASSERT_TRUE(c.toggleBreakpoint(source, line).ok);
    EXPECT_EQ(c.breakpointLines(source), std::vector<std::uint32_t>{line});

    std::vector<DebugController::Report> reports;
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });

    ASSERT_TRUE(c.start(DEBUG_FIXTURE_EXE).ok);
    c.session().waitForStop();   // initial break
    ASSERT_TRUE(c.resume().ok);
    c.session().waitForStop();   // breakpoint
    c.poll();

    ASSERT_FALSE(reports.empty());
    const DebugController::Report& last = reports.back();
    EXPECT_EQ(last.state, dbg::SessionState::Paused);
    EXPECT_EQ(last.current.line, line);
    EXPECT_NE(last.text.find("Call stack"), std::string::npos) << last.text;
    EXPECT_NE(last.text.find("Locals"), std::string::npos) << last.text;

    const std::size_t before = reports.size();
    c.poll();   // same version: nothing new
    EXPECT_EQ(reports.size(), before);

    ASSERT_TRUE(c.toggleBreakpoint(source, line).ok);   // toggles off
    EXPECT_TRUE(c.breakpointLines(source).empty());
    c.stop();
}

// What the harness does on Start Debugging then F10: poll() alone runs past the loader stop, then a step moves the line.
TEST(DebugController, LaunchRunsToBreakpointThenStepOverAdvancesLine) {
    DebugController c;
    const std::filesystem::path source = DEBUG_FIXTURE_SOURCE;
    const std::uint32_t sumLine = lineOf("MARK_SUM");
    const std::uint32_t afterLine = lineOf("MARK_AFTER");
    ASSERT_TRUE(c.toggleBreakpoint(source, sumLine).ok);

    std::vector<DebugController::Report> reports;
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });
    ASSERT_TRUE(c.start(DEBUG_FIXTURE_EXE).ok);

    auto pollUntilLine = [&](std::uint32_t want) {
        for (int i = 0; i < 200 && (reports.empty() || reports.back().current.line != want); ++i) {
            c.poll();
            ::Sleep(25);
        }
        return !reports.empty() && reports.back().current.line == want;
    };
    ASSERT_TRUE(pollUntilLine(sumLine));

    ASSERT_TRUE(c.stepOver().ok);
    EXPECT_TRUE(pollUntilLine(afterLine));
    c.stop();
}
