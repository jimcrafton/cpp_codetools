// DebugController (the testharness's debug front end), driven without a window.
#include "../extension/NativeEditControls/DebugController.h"

#include <dbg/service.h>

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

// A debugger that isn't Windows': a program of two lines, elsewhere.
class FakeSession : public dbg::IDebugSession {
public:
    explicit FakeSession(bool& ended) : ended_(ended) {}
    ~FakeSession() override { ended_ = true; }

    dbg::Result launch(const dbg::LaunchOptions& options) override {
        launched = options;
        return stop(dbg::StopKind::InitialBreak, 0);
    }
    dbg::Result attach(std::uint32_t, const paths::SymbolPath&) override { return dbg::Result::fail("not on this host"); }
    dbg::Result openDump(const paths::CheckedPath&, const paths::SymbolPath&) override { return dbg::Result::fail("no dumps"); }
    void terminate() override { state(dbg::SessionState::Exited); }
    dbg::Result detach() override { return dbg::Result::fail("can't detach"); }
    dbg::Result breakNow() override { return stop(dbg::StopKind::Break, 1); }
    void setExceptionPolicy(const dbg::ExceptionPolicy&) override {}
    dbg::Result resume() override { return snapshot_.breakpoints.empty() ? state(dbg::SessionState::Running) : stop(dbg::StopKind::Breakpoint, snapshot_.breakpoints[0].requested.line); }
    dbg::Result stepOver() override { return stop(dbg::StopKind::Step, snapshot_.current.line + 1); }
    dbg::Result stepInto() override { return stepOver(); }
    dbg::Result stepOut() override { return stepOver(); }
    using dbg::IDebugSession::addBreakpoint;
    dbg::Result addBreakpoint(const dbg::BreakpointSpec& spec, std::uint32_t* id) override {
        dbg::BreakpointInfo bp;
        bp.id = 7;
        bp.requested.file = spec.file;
        bp.requested.line = spec.line;
        snapshot_.breakpoints.push_back(bp);
        ++snapshot_.version;
        if (id != nullptr) {
            *id = bp.id;
        }
        return {};
    }
    dbg::Result addDataBreakpoint(const dbg::DataBreakpointSpec&, std::uint32_t*) override { return dbg::Result::fail("no data breakpoints"); }
    dbg::Result removeBreakpoint(std::uint32_t) override {
        snapshot_.breakpoints.clear();
        ++snapshot_.version;
        return {};
    }
    dbg::Result setBreakpointEnabled(std::uint32_t, bool) override { return {}; }
    dbg::Snapshot snapshot() const override { return snapshot_; }
    dbg::Snapshot waitForStop(std::chrono::milliseconds) override { return snapshot_; }
    std::string console() const override { return "from the fake"; }
    dbg::Result selectThread(std::uint32_t) override { return {}; }
    dbg::Result selectFrame(std::uint32_t) override { return {}; }
    dbg::Result locals(std::vector<dbg::Variable>& out) override {
        out = {{"seven", "int", "7", "seven", false}};
        return {};
    }
    dbg::Result children(const std::string&, std::vector<dbg::Variable>&, std::size_t) override { return dbg::Result::fail("none"); }
    dbg::EvalResult evaluate(const std::string&) override { return {true, "int", "42", ""}; }
    dbg::Result readMemory(std::uint64_t, std::size_t, std::vector<std::uint8_t>&) override { return dbg::Result::fail("no memory"); }
    dbg::Result registers(std::vector<dbg::RegisterValue>&) override { return dbg::Result::fail("no registers"); }
    dbg::Result modules(std::vector<dbg::ModuleInfo>&) override { return dbg::Result::fail("no modules"); }
    dbg::Result threads(std::vector<dbg::ThreadInfo>&) override { return dbg::Result::fail("no threads"); }
    dbg::Result disassemble(std::uint64_t, std::uint32_t, std::vector<std::string>&) override { return dbg::Result::fail("no disassembly"); }
    std::string execute(const std::string&) override { return {}; }

    dbg::LaunchOptions launched;

private:
    dbg::Result state(dbg::SessionState now) {
        snapshot_.state = now;
        snapshot_.stack.clear();
        ++snapshot_.version;
        return {};
    }
    dbg::Result stop(dbg::StopKind kind, std::uint32_t line) {
        state(dbg::SessionState::Paused);
        ++snapshot_.stops;
        snapshot_.stop.kind = kind;
        snapshot_.current.file = "there.cpp";
        snapshot_.current.line = line;
        dbg::StackFrame frame;
        frame.ip = 0x1000 + line;
        frame.function = "main";
        frame.where = snapshot_.current;
        snapshot_.stack = {frame};
        return {};
    }

    bool& ended_;
    dbg::Snapshot snapshot_;
};

} // namespace

// RH-4: the panels' controller and the tools' service work over any debugger, and the same one.
TEST(DebugController, WorksOverAnotherDebugger) {
    bool ended = false;
    {
        auto owned = std::make_unique<FakeSession>(ended);
        FakeSession& fake = *owned;
        DebugController c(std::move(owned));
        dbg::DebugService tools(c.session());
        DebugController::Report last;
        c.setChangedHandler([&last](const DebugController::Report& r) { last = r; });
        ASSERT_TRUE(c.toggleBreakpoint("there.cpp", 5).ok);
        ASSERT_TRUE(c.start("prog", "a b").ok);
        EXPECT_EQ(fake.launched.args, "a b");
        c.poll();   // past the initial break
        c.poll();
        EXPECT_EQ(last.state, dbg::SessionState::Paused);
        EXPECT_EQ(last.current.line, 5u);
        ASSERT_EQ(c.locals().size(), 1u);
        EXPECT_EQ(c.locals()[0].var.value, "7");
        EXPECT_NE(tools.snapshotText().find("there.cpp"), std::string::npos) << tools.snapshotText();
        const std::string stepped = mcp::toJsonText(tools.callText("debug_step_over", ""));
        EXPECT_NE(stepped.find("\"ok\":true"), std::string::npos) << stepped;
        c.poll();
        EXPECT_EQ(last.current.line, 6u) << "the panels follow the tools";
        EXPECT_EQ(c.attach(1).error, "not on this host");
        EXPECT_FALSE(ended);
    }
    EXPECT_TRUE(ended);
    EXPECT_THROW(DebugController{std::unique_ptr<dbg::IDebugSession>()}, std::runtime_error);
}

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
        ASSERT_TRUE(c.attach(pi.dwProcessId, paths::SymbolPath::parse(std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path().u8string())).ok);
        const dbg::Snapshot stop = c.session().waitForStop();
        EXPECT_EQ(stop.state, dbg::SessionState::Paused);
        EXPECT_EQ(stop.processId.value_or(0), pi.dwProcessId);
        EXPECT_TRUE(c.active());
        ASSERT_TRUE(c.detach().ok);
        EXPECT_FALSE(c.session().snapshot().processId.has_value()) << "it runs on, but isn't ours";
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

// The margin shows a breakpoint where it went; there and on the line asked for it can be toggled.
TEST(DebugController, AMovedBreakpointIsMarkedOnItsLineWithCode) {
    DebugController c;
    const std::filesystem::path source = std::filesystem::path(DEBUG_LINES_DIR) / "main.cpp";
    std::ifstream in(source);
    std::string text;
    std::uint32_t n = 0;
    std::uint32_t blank = 0;
    std::uint32_t code = 0;
    while (std::getline(in, text)) {
        ++n;
        blank = text.find("MARK_BLANK") != std::string::npos ? n : blank;
        code = text.find("MARK_NEXT_CODE") != std::string::npos ? n : code;
    }
    ASSERT_NE(blank, 0u);
    ASSERT_TRUE(c.toggleBreakpoint(source, blank).ok);
    EXPECT_EQ(c.breakpointLines(source), std::vector<std::uint32_t>{blank});
    ASSERT_TRUE(c.start(DEBUG_LINES_EXE).ok);
    c.session().waitForStop();
    EXPECT_EQ(c.breakpointLines(source), std::vector<std::uint32_t>{code});
    ASSERT_TRUE(c.toggleBreakpointEnabled(source, code));
    ASSERT_EQ(c.breakpointMarks(source).size(), 1u);
    EXPECT_FALSE(c.breakpointMarks(source)[0].enabled);
    ASSERT_TRUE(c.toggleBreakpoint(source, code).ok);   // the one shown there goes away
    EXPECT_TRUE(c.breakpointLines(source).empty());
    EXPECT_FALSE(c.toggleBreakpointEnabled(source, code));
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

namespace {

// Polls until the controller reports a pause on `line`; true on success.
bool pollToLine(DebugController& c, std::vector<DebugController::Report>& reports, std::uint32_t line) {
    for (int i = 0; i < 300 && (reports.empty() || reports.back().current.line != line); ++i) {
        c.poll();
        ::Sleep(25);
    }
    return !reports.empty() && reports.back().current.line == line;
}

const DebugController::VarNode* findRoot(const std::vector<DebugController::VarNode>& nodes, const std::string& name, std::size_t* index = nullptr) {
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].var.name == name) {
            if (index != nullptr) {
                *index = i;
            }
            return &nodes[i];
        }
    }
    return nullptr;
}

} // namespace

TEST(DebugController, ExpandLoadsChildrenAndStaysOpenAcrossAStep) {
    DebugController c;
    const std::filesystem::path source = DEBUG_FIXTURE_SOURCE;
    ASSERT_TRUE(c.toggleBreakpoint(source, lineOf("MARK_AFTER")).ok);
    std::vector<DebugController::Report> reports;
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });
    ASSERT_TRUE(c.start(DEBUG_FIXTURE_EXE).ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER")));

    EXPECT_FALSE(c.locals().empty());
    EXPECT_FALSE(reports.back().stack.empty());
    EXPECT_EQ(reports.back().selectedFrame, 0u);

    // The step to MARK_LOCALS-ish lines declares p; expand it once it exists.
    ASSERT_TRUE(c.stepOver().ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER") + 1));
    ASSERT_TRUE(c.stepOver().ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER") + 2));

    std::size_t pIndex = 0;
    const DebugController::VarNode* p = findRoot(c.locals(), "p", &pIndex);
    ASSERT_NE(p, nullptr);
    ASSERT_TRUE(p->var.hasChildren);
    EXPECT_FALSE(p->loaded);
    ASSERT_TRUE(c.expand(false, {pIndex}));
    p = findRoot(c.locals(), "p");
    EXPECT_TRUE(p->loaded);
    EXPECT_FALSE(p->children.empty());

    ASSERT_TRUE(c.stepOver().ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER") + 3));
    p = findRoot(c.locals(), "p");
    ASSERT_NE(p, nullptr);
    EXPECT_TRUE(p->loaded) << "an open node stays open after a step";

    c.collapse(false, {pIndex});
    c.stop();
}

TEST(DebugController, StepMarksChangedValuesAndSelectFrameRereadsLocals) {
    DebugController c;
    const std::filesystem::path source = DEBUG_FIXTURE_SOURCE;
    ASSERT_TRUE(c.toggleBreakpoint(source, lineOf("MARK_SUM")).ok);
    std::vector<DebugController::Report> reports;
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });
    ASSERT_TRUE(c.start(DEBUG_FIXTURE_EXE).ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_SUM")));
    const std::string before = findRoot(c.locals(), "sum")->var.value;

    ASSERT_TRUE(c.stepOver().ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER")));
    const DebugController::VarNode* sum = findRoot(c.locals(), "sum");
    ASSERT_NE(sum, nullptr);
    if (sum->var.value != before) {
        EXPECT_TRUE(sum->changed);
    }
    const DebugController::VarNode* a = findRoot(c.locals(), "a");
    ASSERT_NE(a, nullptr);
    EXPECT_FALSE(a->changed);

    // Frame 1 is main: different locals, and the report names the selected frame's source.
    ASSERT_GE(reports.back().stack.size(), 2u);
    ASSERT_TRUE(c.selectFrame(1).ok);
    EXPECT_EQ(c.selectedFrame(), 1u);
    EXPECT_EQ(reports.back().selectedFrame, 1u);
    EXPECT_EQ(findRoot(c.locals(), "sum"), nullptr);
    ASSERT_TRUE(c.selectFrame(0).ok);
    EXPECT_NE(findRoot(c.locals(), "sum"), nullptr);
    c.stop();
}

TEST(DebugController, WatchesEvaluateInTheSelectedFrameAndReportErrors) {
    DebugController c;
    const std::filesystem::path source = DEBUG_FIXTURE_SOURCE;
    ASSERT_TRUE(c.toggleBreakpoint(source, lineOf("MARK_AFTER")).ok);
    std::vector<DebugController::Report> reports;
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });
    c.addWatch("sum * 2");            // added while idle: kept, no value yet
    c.addWatch("no_such_symbol + 1");
    ASSERT_EQ(c.watchNodes().size(), 2u);
    EXPECT_TRUE(c.watchNodes()[0].var.value.empty());

    ASSERT_TRUE(c.start(DEBUG_FIXTURE_EXE).ok);
    ASSERT_TRUE(pollToLine(c, reports, lineOf("MARK_AFTER")));
    ASSERT_EQ(c.watchNodes().size(), 2u);
    EXPECT_FALSE(c.watchNodes()[0].var.value.empty());
    EXPECT_TRUE(c.watchNodes()[0].error.empty());
    EXPECT_FALSE(c.watchNodes()[1].error.empty());

    c.setWatch(1, "a + b");
    EXPECT_TRUE(c.watchNodes()[1].error.empty());
    EXPECT_EQ(c.watchNodes()[1].var.value, "7");
    c.removeWatch(0);
    ASSERT_EQ(c.watchExpressions().size(), 1u);
    EXPECT_EQ(c.watchExpressions()[0], "a + b");
    c.stop();
}
