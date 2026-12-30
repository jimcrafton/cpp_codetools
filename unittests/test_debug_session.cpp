// cppdebug Phase 0: launch the fixture under dbgeng, break, read the stack, step, run to exit.
#include "dbg/session.h"
#include "dbg/codeview.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstring>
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

TEST(DebugSession, TheProcessIdIsThereWhileTheProgramIs) {
    DebugSession s;
    EXPECT_FALSE(s.snapshot().processId.has_value());
    for (int run = 0; run < 2; ++run) {
        ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
        EXPECT_FALSE(run == 1 && s.snapshot().state == SessionState::Launching && s.snapshot().processId.has_value()) << "the last run's";
        const Snapshot first = s.waitForStop();
        ASSERT_EQ(first.stop.kind, StopKind::InitialBreak) << first.error;
        ASSERT_TRUE(first.processId.has_value());
        HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, *first.processId);
        ASSERT_NE(process, nullptr);
        wchar_t path[MAX_PATH] = {};
        DWORD length = MAX_PATH;
        EXPECT_TRUE(::QueryFullProcessImageNameW(process, 0, path, &length));
        ::CloseHandle(process);
        EXPECT_EQ(std::filesystem::path(path).filename(), std::filesystem::path(DEBUG_FIXTURE_EXE).filename());

        ASSERT_TRUE(s.resume().ok);
        const Snapshot last = s.waitForStop();
        ASSERT_EQ(last.state, SessionState::Exited);
        EXPECT_FALSE(last.processId.has_value());
    }
    ASSERT_TRUE(s.launch(fixtureLaunch("spin")).ok);
    ASSERT_TRUE(s.waitForStop().processId.has_value());
    s.terminate();
    EXPECT_FALSE(s.snapshot().processId.has_value());
}

TEST(DebugSession, TheLaunchsEnvironmentReachesTheProgram) {
    DebugSession s;
    LaunchOptions o = fixtureLaunch("env");
    char root[MAX_PATH] = {};
    ::GetEnvironmentVariableA("SystemRoot", root, MAX_PATH);
    o.environment = {"DEBUG_FIXTURE_ENV=set here", std::string("SystemRoot=") + root};
    ASSERT_TRUE(s.launch(o).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused) << s.console();
    ASSERT_TRUE(s.resume().ok);
    EXPECT_EQ(s.waitForStop().exitCode.value_or(99), 0u);
}

// The fixture links incrementally: the call goes through an ILT jump stub, which has no lines and must not be a stop.
TEST(DebugSession, StepIntoACallStopsInTheCalleesSource) {
    DebugSession s;
    const uint32_t callLine = lineOf("MARK_CALL");
    uint32_t id = 0;
    ASSERT_TRUE(s.addBreakpoint(DEBUG_FIXTURE_SOURCE, callLine, &id).ok);
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    ASSERT_EQ(snap.current.line, callLine);

    ASSERT_TRUE(s.stepInto().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    ASSERT_FALSE(snap.stack.empty());
    EXPECT_EQ(snap.stack[0].function, "compute") << snap.stack[0].function;
    EXPECT_NE(snap.current.line, 0u) << "stopped without source";
    s.terminate();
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
        ASSERT_TRUE(s.attach(pi.dwProcessId, paths::SymbolPath::parse(exeDir())).ok);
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
        ASSERT_TRUE(s.attach(pi.dwProcessId, paths::SymbolPath::parse(exeDir())).ok);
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
    ASSERT_TRUE(s.openDump(paths::CheckedPath::check(dump.wstring()), paths::SymbolPath::parse(exeDir())).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
    EXPECT_FALSE(snap.processId.has_value());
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

// ---- PDB paths recorded in binaries (docs/ide-mcp-security.md §2): SYMOPT_IGNORE_CVREC, local folders added back.

namespace {

// The fixture mapped as an image (sections at their RVAs), as the reader sees a module in memory.
struct MappedImage {
    HMODULE module = nullptr;
    const unsigned char* base = nullptr;
    size_t size = 0;
    explicit MappedImage(const std::filesystem::path& file) {
        module = ::LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (module != nullptr) {
            base = reinterpret_cast<const unsigned char*>(reinterpret_cast<uintptr_t>(module) & ~uintptr_t(3));
            auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            size = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew)->OptionalHeader.SizeOfImage;
        }
    }
    ~MappedImage() {
        if (module != nullptr) {
            ::FreeLibrary(module);
        }
    }
    std::string pdbPath() const {
        return recordedPdbPath([this](uint64_t rva, void* out, uint32_t n) {
            if (rva + n > size) {
                return false;
            }
            std::memcpy(out, base + rva, n);
            return true;
        });
    }
};

// A temp folder with copies of the fixture exe and DLL and none of their PDBs.
struct FixtureCopy {
    std::filesystem::path dir;
    std::filesystem::path exe;
    explicit FixtureCopy(const char* name) {
        dir = std::filesystem::temp_directory_path() / (std::string(name) + "_" + std::to_string(::GetCurrentProcessId()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const std::filesystem::path from = std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path();
        exe = dir / "cppdebug_fixture.exe";
        std::filesystem::copy_file(DEBUG_FIXTURE_EXE, exe);
        std::filesystem::copy_file(from / "cppdebug_fixture_dll.dll", dir / "cppdebug_fixture_dll.dll");
    }
    ~FixtureCopy() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    // Replaces the PDB path a copy records (same length or shorter, padded with NULs).
    static bool patchRecordedPath(const std::filesystem::path& file, const std::string& recorded, const std::string& replacement) {
        std::string bytes;
        {
            std::ifstream in(file, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const size_t at = bytes.find(recorded + '\0');
        if (at == std::string::npos || replacement.size() > recorded.size()) {
            return false;
        }
        std::string padded = replacement;
        padded.resize(recorded.size(), '\0');
        bytes.replace(at, padded.size(), padded);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return static_cast<bool>(out);
    }
};

size_t countOf(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

} // namespace

TEST(DebugPdbPaths, TheRsdsReaderFindsTheFixturesPdb) {
    MappedImage image(DEBUG_FIXTURE_EXE);
    ASSERT_NE(image.module, nullptr) << ::GetLastError();
    const std::string pdb = image.pdbPath();
    ASSERT_FALSE(pdb.empty());
    const std::filesystem::path expected = std::filesystem::path(DEBUG_FIXTURE_EXE).replace_extension(".pdb");
    EXPECT_TRUE(std::filesystem::path(pdb).is_absolute()) << pdb;
    EXPECT_TRUE(std::filesystem::equivalent(std::filesystem::u8path(pdb), expected)) << pdb;

    EXPECT_TRUE(recordedPdbPath([](uint64_t, void*, uint32_t) { return false; }).empty()) << "nothing readable";
    const char junk[64] = "not a PE file";
    EXPECT_TRUE(recordedPdbPath([&junk](uint64_t rva, void* out, uint32_t n) {
                    if (rva + n > sizeof junk) {
                        return false;
                    }
                    std::memcpy(out, junk + rva, n);
                    return true;
                }).empty());
}

TEST(DebugPdbPaths, APdbNextToTheExeHasLineNumbers) {
    DebugSession s;
    uint32_t id = 0;
    ASSERT_TRUE(s.addBreakpoint(DEBUG_FIXTURE_SOURCE, lineOf("MARK_SUM"), &id).ok);
    ASSERT_TRUE(s.launch(fixtureLaunch()).ok);
    ASSERT_EQ(s.waitForStop().state, SessionState::Paused);
    ASSERT_TRUE(s.resume().ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    EXPECT_EQ(snap.stop.breakpointId, id);
    EXPECT_EQ(snap.current.line, lineOf("MARK_SUM"));
    EXPECT_EQ(s.console().find("not loading symbols"), std::string::npos) << s.console();
    s.terminate();
}

// The copies' PDBs are only at the absolute paths they record: the exe's in the build folder, the DLL's in a folder of
// its own, which joins the symbol path while the target runs (the DLL loads after the initial break, with a breakpoint
// already waiting for it: its symbols must not have been looked for yet).
TEST(DebugPdbPaths, APdbOnlyAtItsRecordedLocalPathHasLineNumbers) {
    FixtureCopy copy("cppdebug_pdb_recorded");
    ASSERT_FALSE(std::filesystem::exists(copy.dir / "cppdebug_fixture.pdb"));
    // Each PDB moves to a short folder of its own and the copy records that path (the build folder holds both).
    std::vector<std::filesystem::path> pdbDirs;
    struct Cleanup {
        std::vector<std::filesystem::path>& dirs;
        ~Cleanup() {
            for (const auto& dir : dirs) {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        }
    } cleanup{pdbDirs};
    for (const char* name : {"cppdebug_fixture.exe", "cppdebug_fixture_dll.dll"}) {
        const std::filesystem::path image = copy.dir / name;
        const std::string recorded = MappedImage(image).pdbPath();
        ASSERT_FALSE(recorded.empty()) << name;
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("cpdb" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(pdbDirs.size()));
        const std::filesystem::path pdb = dir / std::filesystem::u8path(recorded).filename();
        if (pdb.u8string().size() > recorded.size()) {
            GTEST_SKIP() << "the temp folder's path is longer than the build's: " << pdb.u8string();
        }
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        pdbDirs.push_back(dir);
        std::filesystem::copy_file(std::filesystem::u8path(recorded), pdb);
        ASSERT_TRUE(FixtureCopy::patchRecordedPath(image, recorded, pdb.u8string())) << name;
    }
    DebugSession s;
    uint32_t dllBp = 0;
    ASSERT_TRUE(s.addBreakpoint(DEBUG_FIXTURE_DLL_SOURCE, lineOfIn(DEBUG_FIXTURE_DLL_SOURCE, "MARK_DLL"), &dllBp).ok);
    LaunchOptions o;
    o.exe = copy.exe;
    o.args = "dll";
    ASSERT_TRUE(s.launch(o).ok);   // symbol path: the copy's folder, which has no PDB
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    ASSERT_TRUE(s.resume().ok);
    snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << s.console();
    EXPECT_EQ(snap.stop.breakpointId, dllBp) << s.console();
    EXPECT_EQ(snap.current.line, lineOfIn(DEBUG_FIXTURE_DLL_SOURCE, "MARK_DLL"));
    ASSERT_GE(snap.stack.size(), 2u);
    EXPECT_EQ(snap.stack[0].function, "dll_work");
    EXPECT_EQ(snap.stack[1].function, "main") << "the exe's lines too";
    EXPECT_NE(snap.stack[1].where.line, 0u);
    std::vector<ModuleInfo> mods;
    ASSERT_TRUE(s.modules(mods).ok);
    for (const ModuleInfo& m : mods) {
        if (m.name == "cppdebug_fixture" || m.name == "cppdebug_fixture_dll") {
            EXPECT_EQ(m.symbols, "pdb") << m.name;
        }
    }
    EXPECT_EQ(s.console().find("not loading symbols"), std::string::npos) << s.console();
    s.terminate();
}

TEST(DebugPdbPaths, ARecordedShareIsNeverContacted) {
    std::string recorded = MappedImage(DEBUG_FIXTURE_EXE).pdbPath();
    ASSERT_FALSE(recorded.empty());
    FixtureCopy copy("cppdebug_pdb_share");
    const std::string share = "\\\\127.0.0.1\\x\\y.pdb";
    ASSERT_TRUE(FixtureCopy::patchRecordedPath(copy.exe, recorded, share));
    ASSERT_EQ(MappedImage(copy.exe).pdbPath(), share);

    DebugSession s;
    LaunchOptions o;
    o.exe = copy.exe;
    ASSERT_TRUE(s.launch(o).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    const std::string line = "not loading symbols from the path recorded in cppdebug_fixture.exe: " + share +
                             "; add a local symbol folder to load them";
    EXPECT_EQ(countOf(s.console(), line), 1u) << s.console();

    // Load its symbols now, with dbghelp reporting every place it looks: never the share.
    std::string noisy = s.execute("!sym noisy");
    noisy += s.execute(".reload /f");
    noisy += s.execute("lm m cppdebug_fixture");
    std::vector<ModuleInfo> mods;
    ASSERT_TRUE(s.modules(mods).ok);
    const auto it = std::find_if(mods.begin(), mods.end(), [](const ModuleInfo& m) { return m.base != 0 && m.image.filename() != L"ntdll.dll" && m.image.extension() == L".exe"; });
    ASSERT_NE(it, mods.end());
    EXPECT_NE(it->symbols, "pdb");
    const std::string all = s.console() + noisy;
    EXPECT_EQ(countOf(all, "127.0.0.1"), 1u) << all;   // only the line above
    s.terminate();
}

// A dump of the fixture opened with a symbol path that has no PDB: the dump's recorded local path finds it.
TEST(DebugPdbPaths, ADumpFindsItsPdbAtTheRecordedLocalPath) {
    std::filesystem::path dump = std::filesystem::temp_directory_path() / "cppdebug_fixture_pdbpath.dmp";
    std::filesystem::remove(dump);
    {
        AtLocals t;
        ASSERT_TRUE(t.ok);
        t.s.execute(".dump /ma \"" + dump.string() + "\"");
    }
    ASSERT_TRUE(std::filesystem::exists(dump));
    FixtureCopy empty("cppdebug_pdb_dump");   // a folder without the PDB, as the symbol path
    DebugSession s;
    ASSERT_TRUE(s.openDump(paths::CheckedPath::check(dump.wstring()), paths::SymbolPath::parse(empty.dir.u8string())).ok);
    Snapshot snap = s.waitForStop();
    ASSERT_EQ(snap.state, SessionState::Paused) << snap.error << s.console();
    const auto compute = std::find_if(snap.stack.begin(), snap.stack.end(), [](const StackFrame& f) { return f.function == "compute"; });
    ASSERT_NE(compute, snap.stack.end()) << s.console();
    EXPECT_NE(compute->where.line, 0u);
    s.terminate();
    std::filesystem::remove(dump);
}

TEST(DebugPdbPaths, ADumpPathMustBeAFile) {
    DebugSession s;
    EXPECT_FALSE(s.openDump(paths::CheckedPath::check(L"\\\\.\\pipe\\x")).ok);
    EXPECT_FALSE(s.openDump(paths::CheckedPath::check(L"https://example.invalid/a.dmp")).ok);
    EXPECT_FALSE(s.openDump(paths::CheckedPath::check(L"")).ok);
}
