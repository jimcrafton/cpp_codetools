// cppdebug Phase 0: launch the fixture under dbgeng, break, read the stack, step, run to exit.
#include "dbg/session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

#include <windows.h>

using namespace dbg;

namespace {

uint32_t lineOf(const std::string& marker) {
    std::ifstream in(DEBUG_FIXTURE_SOURCE);
    std::string text;
    uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

LaunchOptions fixtureLaunch(const std::string& args = {}) {
    LaunchOptions o;
    o.exe = DEBUG_FIXTURE_EXE;
    o.args = args;
    return o;
}

} // namespace

TEST(DebugSession, LaunchStopsAtInitialBreakThenRunsToExit) {
    DebugSession s;
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::InitialBreak);

    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    EXPECT_EQ(snap.state, SessionState::Exited) << snap.error << s.console();
    ASSERT_TRUE(snap.exitCode.has_value());
    EXPECT_EQ(*snap.exitCode, 0u);
}

TEST(DebugSession, SourceBreakpointHitsWithStackThenSteps) {
    DebugSession s;
    uint32_t sumLine = lineOf("MARK_SUM");
    uint32_t afterLine = lineOf("MARK_AFTER");
    ASSERT_NE(sumLine, 0u);

    uint32_t id = 0;
    ASSERT_TRUE(s.addBreakpoint(DEBUG_FIXTURE_SOURCE, sumLine, &id).ok); // before launch
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    ASSERT_EQ(snap.breakpoints.size(), 1u);
    EXPECT_FALSE(snap.breakpoints[0].pending) << s.console();

    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(snap.stop.breakpointId, id);
    EXPECT_EQ(snap.current.line, sumLine);
    ASSERT_GE(snap.stack.size(), 2u);
    EXPECT_EQ(snap.stack[0].function, "compute");
    EXPECT_EQ(snap.stack[1].function, "main");
    EXPECT_EQ(snap.stack[1].where.line, lineOf("MARK_CALL"));

    ASSERT_TRUE(s.stepOver().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    EXPECT_EQ(snap.stop.kind, StopKind::Step);
    EXPECT_EQ(snap.current.line, afterLine);

    ASSERT_TRUE(s.stepOut().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    EXPECT_EQ(snap.stack[0].function, "main");

    ASSERT_TRUE(s.removeBreakpoint(id).ok);
    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    EXPECT_EQ(snap.state, SessionState::Exited);
    EXPECT_EQ(snap.exitCode.value_or(99), 0u);
}

TEST(DebugSession, IllegalCommandsReturnErrors) {
    DebugSession s;
    EXPECT_FALSE(s.resume().ok); // nothing launched
    EXPECT_FALSE(s.stepOver().ok);
    LaunchOptions bad;
    bad.exe = "no_such_file.exe";
    EXPECT_FALSE(s.launch(bad).ok);
    EXPECT_FALSE(s.removeBreakpoint(42).ok);
}

TEST(DebugSession, TerminateWhileRunningLeavesExited) {
    DebugSession s;
    ASSERT_TRUE(s.launch(fixtureLaunch("spin")).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    EXPECT_EQ(s.snapshot().state, SessionState::Running);
    s.terminate();
    EXPECT_EQ(s.snapshot().state, SessionState::Exited);
}

TEST(DebugSession, DestroyWhileRunningDoesNotHang) {
    auto s = std::make_unique<DebugSession>();
    ASSERT_TRUE(s->launch(fixtureLaunch("spin")).ok);
    ASSERT_EQ(s->waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s->resume().ok);
    s.reset();
}

TEST(DebugSession, RelaunchAfterExit) {
    DebugSession s;
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(s.launch(fixtureLaunch()).ok) << i;
        ASSERT_EQ(s.waitForStop().state, SessionState::Paused) << i;
        ASSERT_TRUE(s.resume().ok);
        EXPECT_EQ(s.waitForStop().state, SessionState::Exited) << i;
    }
}

namespace {

// Paused in compute() at MARK_LOCALS, all locals initialised.
struct AtLocals {
    DebugSession s;
    Snapshot snap;
    bool ok = false;

    AtLocals() {
        s.addBreakpoint(DEBUG_FIXTURE_SOURCE, lineOf("MARK_LOCALS"));
        if (!s.launch(fixtureLaunch()).ok || s.waitForStop().state != SessionState::Paused || !s.resume().ok) {
            return;
        }
        snap = s.waitForStop();
        ok = snap.state == SessionState::Paused && snap.stop.kind == StopKind::Breakpoint;
    }
};

const Variable* find(const std::vector<Variable>& v, const std::string& name) {
    for (auto& x : v) {
        if (x.name == name) {
            return &x;
        }
    }
    return nullptr;
}

} // namespace

TEST(DebugInspection, LocalsAndArgumentsWithReadableValues) {
    AtLocals t;
    ASSERT_TRUE(t.ok) << t.s.console();
    std::vector<Variable> vars;
    ASSERT_TRUE(t.s.locals(vars).ok);
    ASSERT_TRUE(find(vars, "a") && find(vars, "b") && find(vars, "sum") && find(vars, "p"));
    EXPECT_EQ(find(vars, "a")->value, "3");
    EXPECT_EQ(find(vars, "sum")->value, "7");
    EXPECT_EQ(find(vars, "doubled")->value, "14");
    ASSERT_TRUE(find(vars, "s"));
    EXPECT_EQ(find(vars, "s")->value, "\"hello\"");
    ASSERT_TRUE(find(vars, "v"));
    EXPECT_NE(find(vars, "v")->value.find("size=0x3"), std::string::npos) << find(vars, "v")->value;
    EXPECT_TRUE(find(vars, "v")->hasChildren);
    EXPECT_FALSE(find(vars, "sum")->hasChildren);
}

TEST(DebugInspection, ChildrenOfStructAndVector) {
    AtLocals t;
    ASSERT_TRUE(t.ok);
    std::vector<Variable> kids;
    ASSERT_TRUE(t.s.children("p", kids).ok);
    ASSERT_TRUE(find(kids, "hp"));
    EXPECT_EQ(find(kids, "hp")->value, "42");
    ASSERT_TRUE(find(kids, "name"));
    EXPECT_EQ(find(kids, "name")->value, "\"hero\"");

    ASSERT_TRUE(t.s.children("v", kids).ok);
    ASSERT_TRUE(find(kids, "[0]") && find(kids, "[2]"));
    EXPECT_EQ(find(kids, "[0]")->value, "1");
    EXPECT_EQ(find(kids, "[2]")->value, "3");
    EXPECT_EQ(find(kids, "[1]")->expression, "v[1]");
    ASSERT_TRUE(find(kids, "[capacity]"));

    // A child's expression evaluates on its own, and a cap is honoured.
    EXPECT_EQ(t.s.evaluate(find(kids, "[1]")->expression).value, "2");
    ASSERT_TRUE(t.s.children("v", kids, 2).ok);
    EXPECT_LE(kids.size(), 2u);
}

TEST(DebugInspection, EvaluateUsesCppSyntaxAndReportsErrors) {
    AtLocals t;
    ASSERT_TRUE(t.ok);
    EvalResult r = t.s.evaluate("sum*2");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.value, "14");
    EXPECT_EQ(t.s.evaluate("a + b").value, "7");
    EvalResult bad = t.s.evaluate("nosuchname + 1");
    EXPECT_FALSE(bad.ok);
    EXPECT_FALSE(bad.error.empty());
}

TEST(DebugInspection, SelectFrameChangesScope) {
    AtLocals t;
    ASSERT_TRUE(t.ok);
    ASSERT_TRUE(t.s.selectFrame(1).ok);
    EXPECT_EQ(t.s.evaluate("argc").value, "1");
    std::vector<Variable> vars;
    ASSERT_TRUE(t.s.locals(vars).ok);
    EXPECT_TRUE(find(vars, "argc"));
    EXPECT_FALSE(find(vars, "sum"));
    EXPECT_FALSE(t.s.selectFrame(999).ok);
}

TEST(DebugInspection, MemoryRegistersModulesThreadsDisassembly) {
    AtLocals t;
    ASSERT_TRUE(t.ok);

    EvalResult addr = t.s.evaluate("&sum");
    ASSERT_TRUE(addr.ok) << addr.error << "\n" << t.s.execute("dx -r0 &sum");
    uint64_t sumAddress = std::stoull(addr.value, nullptr, 16);
    std::vector<uint8_t> bytes;
    ASSERT_TRUE(t.s.readMemory(sumAddress, 4, bytes).ok);
    ASSERT_EQ(bytes.size(), 4u);
    EXPECT_EQ(bytes[0], 7);
    EXPECT_EQ(bytes[1], 0);
    EXPECT_FALSE(t.s.readMemory(0, 4, bytes).ok);

    std::vector<RegisterValue> regs;
    ASSERT_TRUE(t.s.registers(regs).ok);
    uint64_t rip = 0, rsp = 0;
    for (auto& r : regs) {
        if (r.name == "rip") {
            rip = r.value;
        } else if (r.name == "rsp") {
            rsp = r.value;
        }
    }
    EXPECT_EQ(rip, t.snap.stack[0].ip);
    EXPECT_NE(rsp, 0u);

    std::vector<ModuleInfo> mods;
    ASSERT_TRUE(t.s.modules(mods).ok);
    bool sawFixture = false;
    for (auto& m : mods) {
        if (m.name == "cppdebug_fixture") {
            sawFixture = true;
            EXPECT_EQ(m.symbols, "pdb");
        }
    }
    EXPECT_TRUE(sawFixture);

    std::vector<ThreadInfo> threads;
    ASSERT_TRUE(t.s.threads(threads).ok);
    ASSERT_FALSE(threads.empty());
    EXPECT_TRUE(std::any_of(threads.begin(), threads.end(), [](const ThreadInfo& x) { return x.current; }));

    std::vector<std::string> asmLines;
    ASSERT_TRUE(t.s.disassemble(rip, 3, asmLines).ok);
    EXPECT_EQ(asmLines.size(), 3u);
}

TEST(DebugInspection, RejectedWhileIdle) {
    DebugSession s;
    std::vector<Variable> vars;
    EXPECT_FALSE(s.locals(vars).ok);
    EXPECT_FALSE(s.evaluate("1+1").ok);
    EXPECT_TRUE(s.execute("k").empty());
}

// ---- Phase 2: breakpoints and robustness ----------------------------------------------------

namespace {

uint32_t lineOfIn(const char* file, const std::string& marker) {
    std::ifstream in(file);
    std::string text;
    uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

std::string exeDir() {
    return std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path().string();
}

// Starts the fixture on its own (to be attached to); caller closes the handles.
PROCESS_INFORMATION spawnFixture(const char* mode) {
    std::string cmd = std::string("\"") + DEBUG_FIXTURE_EXE + "\" " + mode;
    STARTUPINFOA si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    ::CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    return pi;
}

// Launches "loop" mode paused at its first MARK_LOOP hit; extra breakpoint settings via spec.
struct LoopSession {
    DebugSession s;
    Snapshot snap;
    uint32_t id = 0;

    bool start(BreakpointSpec spec) {
        spec.file = DEBUG_FIXTURE_SOURCE;
        spec.line = lineOf("MARK_LOOP");
        s.addBreakpoint(spec, &id);
        if (!s.launch(fixtureLaunch("loop")).ok || s.waitForStop().state != SessionState::Paused || !s.resume().ok) {
            return false;
        }
        snap = s.waitForStop();
        return snap.state == SessionState::Paused;
    }
};

} // namespace

TEST(DebugBreakpoints, ConditionFiresOnlyWhenTrue) {
    LoopSession t;
    BreakpointSpec spec;
    spec.condition = "i == 5";
    ASSERT_TRUE(t.start(spec)) << t.s.console();
    EXPECT_EQ(t.snap.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(t.snap.stop.breakpointId, t.id);
    EXPECT_EQ(t.s.evaluate("i").value, "5");
    EXPECT_EQ(t.s.evaluate("total").value, "10");
    ASSERT_EQ(t.snap.breakpoints.size(), 1u);
    EXPECT_EQ(t.snap.breakpoints[0].condition, "i == 5");

    ASSERT_TRUE(t.s.resume().ok);
    Snapshot done = t.s.waitForStop();
    EXPECT_EQ(done.state, SessionState::Exited) << "condition fired again at i=" << t.s.evaluate("i").value;
    EXPECT_EQ(done.exitCode.value_or(99), 0u);
}

TEST(DebugBreakpoints, HitCountStopsOnNthHit) {
    LoopSession t;
    BreakpointSpec spec;
    spec.hitCount = 5;
    ASSERT_TRUE(t.start(spec)) << t.s.console();
    EXPECT_EQ(t.snap.stop.breakpointId, t.id);
    EXPECT_EQ(t.s.evaluate("i").value, "4"); // the 5th pass through the line
}

TEST(DebugBreakpoints, DataBreakpointStopsOnWrite) {
    LoopSession t;
    ASSERT_TRUE(t.start({})) << t.s.console(); // stopped at i == 0, before total += i
    EvalResult addr = t.s.evaluate("&total");
    ASSERT_TRUE(addr.ok) << addr.error;
    DataBreakpointSpec data;
    data.address = std::stoull(addr.value, nullptr, 16);
    uint32_t dataId = 0;
    ASSERT_TRUE(t.s.addDataBreakpoint(data, &dataId).ok);
    ASSERT_TRUE(t.s.removeBreakpoint(t.id).ok);

    ASSERT_TRUE(t.s.resume().ok);
    Snapshot snap = t.s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << t.s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(snap.stop.breakpointId, dataId);
    EXPECT_EQ(t.s.evaluate("total").value, "0"); // i == 0 wrote 0

    ASSERT_TRUE(t.s.resume().ok);
    snap = t.s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused);
    EXPECT_EQ(t.s.evaluate("total").value, "1"); // i == 1

    DataBreakpointSpec bad;
    bad.address = data.address;
    bad.size = 3;
    EXPECT_FALSE(t.s.addDataBreakpoint(bad).ok);
}

TEST(DebugBreakpoints, DeferredBreakpointBindsWhenModuleLoads) {
    DebugSession s;
    uint32_t id = 0;
    ASSERT_TRUE(s.addBreakpoint(DEBUG_FIXTURE_DLL_SOURCE, lineOfIn(DEBUG_FIXTURE_DLL_SOURCE, "MARK_DLL"), &id).ok);
    ASSERT_TRUE(s.launch(fixtureLaunch("dll")).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    ASSERT_EQ(snap.breakpoints.size(), 1u);
    EXPECT_TRUE(snap.breakpoints[0].pending); // the DLL is not loaded yet

    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    EXPECT_EQ(snap.stop.breakpointId, id);
    ASSERT_FALSE(snap.stack.empty());
    EXPECT_EQ(snap.stack[0].function, "dll_work");
    EXPECT_EQ(snap.stack[0].module, "cppdebug_fixture_dll");
    EXPECT_FALSE(snap.breakpoints[0].pending);

    ASSERT_TRUE(s.resume().ok);
    EXPECT_EQ(s.waitForStop().exitCode.value_or(99), 0u);
}

TEST(DebugBreakpoints, UnresolvableBreakpointStaysPendingAndTargetStillRuns) {
    DebugSession s;
    s.addBreakpoint(DEBUG_FIXTURE_SOURCE, 9999);
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused);
    ASSERT_EQ(snap.breakpoints.size(), 1u);
    EXPECT_TRUE(snap.breakpoints[0].pending) << "bound " << snap.breakpoints[0].bound.file << ":"
                                              << snap.breakpoints[0].bound.line << " @" << snap.breakpoints[0].bound.address;
    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    EXPECT_EQ(snap.state, SessionState::Exited) << snap.error << s.console();
    EXPECT_EQ(snap.exitCode.value_or(99), 0u);
}

TEST(DebugRobustness, BreakNowInterruptsSpinningTarget) {
    DebugSession s;
    ASSERT_TRUE(s.launch(fixtureLaunch("spin")).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    EXPECT_FALSE(s.breakNow().ok); // not running yet
    ASSERT_TRUE(s.resume().ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    ASSERT_TRUE(s.breakNow().ok);
    Snapshot snap = s.waitForStop(std::chrono::seconds(10));
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Break);

    // The break runs in an injected thread; the real work is on the other one.
    std::vector<ThreadInfo> threads;
    ASSERT_TRUE(s.threads(threads).ok);
    ASSERT_GE(threads.size(), 2u);
    bool foundMain = false;
    for (auto& th : threads) {
        if (!th.current && s.selectThread(th.engineId).ok) {
            for (auto& f : s.snapshot().stack) {
                foundMain = foundMain || f.function == "main";
            }
        }
    }
    EXPECT_TRUE(foundMain);
    EXPECT_FALSE(s.selectThread(9999).ok);

    ASSERT_TRUE(s.resume().ok);
    s.terminate();
    EXPECT_EQ(s.snapshot().state, SessionState::Exited);
}

TEST(DebugRobustness, TerminateMidStepLeavesExited) {
    DebugSession s;
    s.addBreakpoint(DEBUG_FIXTURE_SOURCE, lineOf("MARK_SUM"));
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.stepOver().ok);
    s.terminate(); // races the step on purpose
    Snapshot snap = s.waitForStop(std::chrono::seconds(10));
    EXPECT_EQ(snap.state, SessionState::Exited);
}

TEST(DebugRobustness, TargetExitingDuringStepIsReported) {
    DebugSession s;
    s.addBreakpoint(DEBUG_FIXTURE_SOURCE, lineOf("MARK_END"));
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    Snapshot snap;
    for (int i = 0; i < 40; ++i) {
        ASSERT_TRUE(s.stepOver().ok);
        snap = s.waitForStop(std::chrono::seconds(10));
        ASSERT_NE(snap.state, SessionState::Running) << "step hung";
        if (snap.state == SessionState::Exited) {
            break;
        }
    }
    EXPECT_EQ(snap.state, SessionState::Exited);
    EXPECT_EQ(snap.exitCode.value_or(99), 0u);
}

TEST(DebugExceptions, AccessViolationStopsFirstThenSecondChanceThenExits) {
    DebugSession s;
    ASSERT_TRUE(s.launch(fixtureLaunch("crash")).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Exception);
    EXPECT_EQ(snap.stop.exceptionCode, 0xC0000005u);
    EXPECT_TRUE(snap.stop.firstChance);
    ASSERT_FALSE(snap.stack.empty());
    EXPECT_EQ(snap.stack[0].function, "main");
    EXPECT_EQ(snap.current.line, lineOf("MARK_CRASH"));

    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused);
    EXPECT_FALSE(snap.stop.firstChance);

    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    EXPECT_EQ(snap.state, SessionState::Exited) << "kind " << (int)snap.stop.kind << " code " << std::hex
                                                << snap.stop.exceptionCode << " first " << snap.stop.firstChance
                                                << " fn " << (snap.stack.empty() ? "" : snap.stack[0].function);
    EXPECT_EQ(snap.exitCode.value_or(0), 0xC0000005u);
}

TEST(DebugExceptions, CppThrowIgnoredUnlessPolicyAsksForIt) {
    {
        DebugSession s;
        ASSERT_TRUE(s.launch(fixtureLaunch("throw")).ok);
        ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
        ASSERT_TRUE(s.resume().ok);
        Snapshot snap = s.waitForStop();
        EXPECT_EQ(snap.state, SessionState::Exited) << "stopped at exception " << std::hex << snap.stop.exceptionCode;
        EXPECT_EQ(snap.exitCode.value_or(99), 0u);
    }
    DebugSession s;
    ExceptionPolicy policy;
    policy.breakOnCpp = true;
    s.setExceptionPolicy(policy);
    ASSERT_TRUE(s.launch(fixtureLaunch("throw")).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused);
    EXPECT_EQ(snap.stop.kind, StopKind::Exception);
    EXPECT_EQ(snap.stop.exceptionCode, 0xE06D7363u);
}

TEST(DebugAttach, AttachInspectDetachLeavesTargetRunning) {
    PROCESS_INFORMATION pi = spawnFixture("spin");
    ASSERT_NE(pi.hProcess, nullptr);
    {
        DebugSession s;
        ASSERT_TRUE(s.attach(pi.dwProcessId, exeDir()).ok);
        Snapshot snap = s.waitForStop();
        ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
        EXPECT_EQ(snap.stop.kind, StopKind::InitialBreak);
        EXPECT_FALSE(snap.stack.empty());
        std::vector<ModuleInfo> mods;
        ASSERT_TRUE(s.modules(mods).ok);
        EXPECT_TRUE(std::any_of(mods.begin(), mods.end(), [](const ModuleInfo& m) { return m.name == "cppdebug_fixture"; }));
        ASSERT_TRUE(s.detach().ok);
        EXPECT_EQ(s.snapshot().state, SessionState::Exited);
    }
    EXPECT_EQ(::WaitForSingleObject(pi.hProcess, 300), (DWORD)WAIT_TIMEOUT); // still alive
    ::TerminateProcess(pi.hProcess, 0);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
}

TEST(DebugAttach, TerminateKillsAttachedTarget) {
    PROCESS_INFORMATION pi = spawnFixture("spin");
    ASSERT_NE(pi.hProcess, nullptr);
    {
        DebugSession s;
        ASSERT_TRUE(s.attach(pi.dwProcessId, exeDir()).ok);
        ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
        s.terminate();
    }
    EXPECT_EQ(::WaitForSingleObject(pi.hProcess, 5000), (DWORD)WAIT_OBJECT_0);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    DebugSession bad;
    ASSERT_TRUE(bad.attach(0x7FFFFFF0).ok); // queued; fails on the engine thread
    Snapshot snap = bad.waitForStop();
    EXPECT_EQ(snap.state, SessionState::Exited);
    EXPECT_FALSE(snap.error.empty());
}

TEST(DebugDump, OpenInspectButCannotRun) {
    std::filesystem::path dump = std::filesystem::temp_directory_path() / "cppdebug_fixture_test.dmp";
    std::filesystem::remove(dump);
    {
        AtLocals t;
        ASSERT_TRUE(t.ok);
        t.s.execute(".dump /ma \"" + dump.string() + "\"");
    }
    ASSERT_TRUE(std::filesystem::exists(dump));

    DebugSession s;
    ASSERT_TRUE(s.openDump(dump, exeDir()).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
    ASSERT_FALSE(snap.stack.empty());
    bool sawCompute = false;
    for (auto& f : snap.stack) {
        sawCompute = sawCompute || f.function == "compute";
    }
    EXPECT_TRUE(sawCompute);
    EXPECT_EQ(s.evaluate("argc").ok, false); // frame 0 is not main
    ASSERT_TRUE(s.selectFrame(0).ok);
    EXPECT_EQ(s.evaluate("sum").value, "7");
    EXPECT_FALSE(s.resume().ok);
    EXPECT_FALSE(s.stepOver().ok);
    s.terminate();
    std::filesystem::remove(dump);
}
