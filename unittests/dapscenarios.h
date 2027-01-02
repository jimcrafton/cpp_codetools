// What a DapSession must do with fixtures/dap/target.cpp, the same for each debugger. remote_tests runs these against the real ones in WSL
// (test_remote_debug.cpp) and can record them; cppdebug_tests runs them against the recordings (test_dap_session.cpp).
#pragma once

#include <dbg/dapsession.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace dapscenarios {

using namespace dbg;

struct Program {
    std::string folder;   // there: target.cpp and target
    bool gdb = false;
    bool mac = false;

    std::filesystem::path source() const { return folder + "/target.cpp"; }
};

inline std::uint32_t lineOf(const std::string& mark) {
    static const std::map<std::string, std::uint32_t> lines = [] {
        std::map<std::string, std::uint32_t> found;
        std::ifstream in(DAP_FIXTURES "/target.cpp");
        std::string line;
        for (std::uint32_t number = 1; std::getline(in, line); ++number) {
            const std::size_t at = line.find("// MARK_");
            if (at != std::string::npos) {
                std::string name = line.substr(at + 8);
                while (!name.empty() && (name.back() < 'A' || name.back() > 'Z')) {
                    name.pop_back();
                }
                found[name] = number;
            }
        }
        return found;
    }();
    const auto found = lines.find(mark);
    return found == lines.end() ? 0 : found->second;
}

inline std::string say(const Snapshot& s) {
    return "state " + std::to_string(static_cast<int>(s.state)) + " stop " + std::to_string(static_cast<int>(s.stop.kind)) + " '" + s.stop.text + "' line " +
        std::to_string(s.current.line) + " error '" + s.error + "'";
}

inline LaunchOptions options(const Program& program, const std::string& mode) {
    LaunchOptions out;
    out.exe = program.folder + "/target";
    out.cwd = program.folder;
    out.args = mode;
    return out;
}

inline Snapshot begin(DapSession& session, const Program& program, const std::string& mode) {
    const Result launched = session.launch(options(program, mode));
    EXPECT_TRUE(launched.ok) << launched.error;
    const Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Paused) << say(s) << "\n" << session.console();
    EXPECT_EQ(s.stop.kind, StopKind::InitialBreak) << say(s);
    EXPECT_TRUE(s.processId.has_value());
    return s;
}

inline Snapshot run(DapSession& session) {
    const Result resumed = session.resume();
    EXPECT_TRUE(resumed.ok) << resumed.error;
    return session.waitForStop();
}

inline void expectExit(const Snapshot& s, std::uint32_t code) {
    EXPECT_EQ(s.state, SessionState::Exited) << say(s);
    EXPECT_EQ(s.exitCode.value_or(12345), code);
    EXPECT_FALSE(s.processId.has_value());
    EXPECT_EQ(s.error, "");
    EXPECT_TRUE(s.stack.empty());
}

inline const Variable* named(const std::vector<Variable>& all, const std::string& name) {
    const auto found = std::find_if(all.begin(), all.end(), [&](const Variable& v) { return v.name == name; });
    return found == all.end() ? nullptr : &*found;
}

inline std::string valueOf(const std::vector<Variable>& all, const std::string& name) {
    const Variable* v = named(all, name);
    return v == nullptr ? "(no " + name + ")" : v->value;
}

inline std::uint64_t address(DapSession& session, const std::string& expression) {
    const EvalResult r = session.evaluate(expression);
    EXPECT_TRUE(r.ok) << r.error;
    return std::strtoull(r.value.c_str(), nullptr, 16);
}

inline void inspects(DapSession& session, const Program& program) {
    std::uint32_t id = 0;
    std::uint32_t never = 0;
    ASSERT_TRUE(session.addBreakpoint(program.source(), lineOf("LOCALS"), &id).ok);
    ASSERT_TRUE(session.addBreakpoint(program.source(), 5000, &never).ok);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, ""));
    Snapshot s = run(session);
    ASSERT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(s.stop.breakpointId, id);
    EXPECT_EQ(s.current.line, lineOf("LOCALS"));
    EXPECT_EQ(s.current.file, program.source());
    ASSERT_GE(s.stack.size(), 2u);
    EXPECT_EQ(s.stack[0].function.rfind("compute", 0), 0u) << s.stack[0].function;
    EXPECT_EQ(s.stack[0].module, "target");
    EXPECT_FALSE(s.stack[0].external);
    EXPECT_EQ(s.stack[1].where.line, lineOf("CALL"));
    ASSERT_EQ(s.breakpoints.size(), 2u);
    EXPECT_FALSE(s.breakpoints[0].pending);
    EXPECT_EQ(s.breakpoints[0].addresses, std::vector<std::uint64_t>{s.stack[0].ip});
    EXPECT_TRUE(s.breakpoints[1].pending);

    std::vector<Variable> locals;
    ASSERT_TRUE(session.locals(locals).ok);
    EXPECT_EQ(valueOf(locals, "a"), "3");
    EXPECT_EQ(valueOf(locals, "sum"), "7");
    EXPECT_EQ(valueOf(locals, "doubled"), "14");
    const Variable* p = named(locals, "p");
    const Variable* v = named(locals, "v");
    ASSERT_TRUE(p != nullptr && v != nullptr);
    EXPECT_TRUE(p->hasChildren);
    EXPECT_FALSE(p->value.empty());
    std::vector<Variable> inside;
    ASSERT_TRUE(session.children(p->expression, inside).ok);
    EXPECT_EQ(valueOf(inside, "hp"), "42");
    EXPECT_NE(valueOf(inside, "name").find("hero"), std::string::npos);
    ASSERT_TRUE(session.children(v->expression, inside).ok);
    ASSERT_EQ(inside.size(), 3u);
    EXPECT_EQ(inside[2].value, "3");
    ASSERT_TRUE(session.children(v->expression, inside, 2).ok);
    EXPECT_EQ(inside.size(), 2u);
    ASSERT_TRUE(session.children("&p", inside).ok);   // not listed before
    EXPECT_FALSE(inside.empty());

    EXPECT_EQ(session.evaluate("sum * 2").value, "14");
    EXPECT_EQ(session.evaluate("p.hp").type, "int");
    EvalResult wrong = session.evaluate("nosuch");
    EXPECT_FALSE(wrong.ok);
    EXPECT_FALSE(wrong.error.empty());
    for (const char* no : {"$_shell(\"true\")", "`version", "", "1\n2"}) {
        EXPECT_FALSE(session.evaluate(no).ok) << no;
    }

    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(session.readMemory(address(session, "&sum"), 4, bytes).ok);
    EXPECT_EQ(bytes, (std::vector<std::uint8_t>{7, 0, 0, 0}));
    EXPECT_FALSE(session.readMemory(0, 4, bytes).ok);
    std::vector<std::string> code;
    ASSERT_TRUE(session.disassemble(s.stack[0].ip, 3, code).ok);
    EXPECT_EQ(code.size(), 3u);
    std::vector<RegisterValue> registers;
    ASSERT_TRUE(session.registers(registers).ok);
    const auto rip = std::find_if(registers.begin(), registers.end(), [](const RegisterValue& r) { return r.name == "rip" || r.name == "pc"; });
    ASSERT_NE(rip, registers.end());
    EXPECT_EQ(rip->value, s.stack[0].ip);
    std::vector<ModuleInfo> modules;
    ASSERT_TRUE(session.modules(modules).ok);
    EXPECT_TRUE(std::any_of(modules.begin(), modules.end(), [](const ModuleInfo& m) { return m.name == "target"; }));
    EXPECT_NE(session.execute(program.gdb ? "print 6 * 7" : "expression 6 * 7").find("42"), std::string::npos);

    // The caller's frame.
    EXPECT_FALSE(session.selectFrame(1000).ok);
    ASSERT_TRUE(session.selectFrame(1).ok);
    EXPECT_FALSE(session.evaluate("sum").ok);
    EXPECT_EQ(session.evaluate("argc").value, "1");
    expectExit(run(session), 0);
    EXPECT_FALSE(session.locals(locals).ok);
}

// What was opened at one stop can be asked for at the next, before what it is in.
inline void remembersWhatWasOpen(DapSession& session, const Program& program) {
    ASSERT_TRUE(session.addBreakpoint(program.source(), lineOf("LOCALS")).ok);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, ""));
    ASSERT_EQ(run(session).state, SessionState::Paused);
    std::vector<Variable> all;
    ASSERT_TRUE(session.children("&p", all).ok);
    ASSERT_FALSE(all.empty());
    std::string inner = all[0].hasChildren ? all[0].expression : "p";
    ASSERT_TRUE(session.children(inner, all).ok);
    ASSERT_FALSE(all.empty());
    const std::size_t count = all.size();
    ASSERT_TRUE(session.stepOver().ok);
    ASSERT_EQ(session.waitForStop().stop.kind, StopKind::Step);
    ASSERT_TRUE(session.children(inner, all).ok);
    EXPECT_EQ(all.size(), count);
    session.terminate();
    EXPECT_EQ(session.snapshot().state, SessionState::Exited);
}

inline void steps(DapSession& session, const Program& program) {
    std::uint32_t id = 0;
    ASSERT_TRUE(session.addBreakpoint(program.source(), lineOf("CALL"), &id).ok);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, ""));
    ASSERT_EQ(run(session).current.line, lineOf("CALL"));
    const auto step = [&](Result (DapSession::*how)()) {
        const std::uint64_t before = session.snapshot().stops;
        EXPECT_TRUE((session.*how)().ok);
        const Snapshot s = session.waitForStop();
        EXPECT_EQ(s.stop.kind, StopKind::Step) << say(s);
        EXPECT_EQ(s.stops, before + 1);
        return s.current.line;
    };
    std::uint32_t line = step(&DapSession::stepInto);
    if (line == lineOf("SUM") - 1) {   // gcc's code for the "{" is a line for gdb
        line = step(&DapSession::stepOver);
    }
    EXPECT_EQ(line, lineOf("SUM"));
    EXPECT_EQ(step(&DapSession::stepOver), lineOf("AFTER"));
    ASSERT_TRUE(session.setBreakpointEnabled(id, false).ok);
    EXPECT_EQ(step(&DapSession::stepOut), lineOf("CALL"));
    EXPECT_EQ(step(&DapSession::stepOver), lineOf("END"));
    session.terminate();
    EXPECT_EQ(session.snapshot().state, SessionState::Exited);
    EXPECT_FALSE(session.stepOver().ok);
}

inline void conditions(DapSession& session, const Program& program) {
    BreakpointSpec spec;
    spec.file = program.source();
    spec.line = lineOf("LOOP");
    spec.hitCount = 3;
    std::uint32_t id = 0;
    ASSERT_TRUE(session.addBreakpoint(spec, &id).ok);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "loop"));
    ASSERT_EQ(run(session).stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(session.evaluate("i").value, "2");
    ASSERT_TRUE(session.removeBreakpoint(id).ok);
    EXPECT_FALSE(session.removeBreakpoint(id).ok);
    spec.hitCount = 0;
    spec.condition = "i == 5";
    ASSERT_TRUE(session.addBreakpoint(spec, &id).ok);
    EXPECT_EQ(run(session).stop.breakpointId, id);
    EXPECT_EQ(session.evaluate("i").value, "5");
    ASSERT_TRUE(session.setBreakpointEnabled(id, false).ok);

    // total is 10 here; i = 5 makes watched 15.
    DataBreakpointSpec data;
    data.address = address(session, "&watched");
    std::uint32_t watch = 0;
    const Result set = session.addDataBreakpoint(data, &watch);
    ASSERT_TRUE(set.ok) << set.error;
    const Snapshot s = run(session);
    EXPECT_EQ(s.stop.kind, StopKind::Breakpoint) << say(s);
    EXPECT_EQ(s.stop.breakpointId, watch);
    EXPECT_EQ(session.evaluate("watched").value, "15");
    ASSERT_TRUE(session.removeBreakpoint(watch).ok);
    spec.condition = "$_shell(\"true\") == 0";
    EXPECT_FALSE(session.addBreakpoint(spec).ok);
    expectExit(run(session), 0);
}

inline void crashes(DapSession& session, const Program& program) {
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "crash"));
    const Snapshot s = run(session);
    EXPECT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stop.kind, StopKind::Exception);
    EXPECT_EQ(s.stop.exceptionCode, 0u);
    EXPECT_NE(s.stop.text.find(program.mac ? "EXC_BAD_ACCESS" : "SIGSEGV"), std::string::npos) << s.stop.text;
    EXPECT_EQ(s.current.line, lineOf("CRASH"));
    if (program.mac) {   // lldb stops at the same instruction again, each time: the crash never reaches the program
        EXPECT_EQ(run(session).current.line, lineOf("CRASH"));
        session.terminate();
        EXPECT_EQ(session.snapshot().state, SessionState::Exited);
        return;
    }
    expectExit(run(session), 128 + 11);
}

inline void throws(DapSession& session, const Program& program) {
    ExceptionPolicy policy;
    policy.breakOnCpp = true;
    session.setExceptionPolicy(policy);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "throw"));
    const Snapshot s = run(session);
    EXPECT_EQ(s.stop.kind, StopKind::Exception) << say(s);
    EXPECT_EQ(s.stop.text, "C++ exception thrown");
    EXPECT_TRUE(std::any_of(s.stack.begin(), s.stack.end(), [](const StackFrame& f) { return f.where.line == lineOf("THROW"); }));
    session.terminate();
    // Off again, and the session is used a second time.
    policy.breakOnCpp = false;
    session.setExceptionPolicy(policy);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "throw"));
    expectExit(run(session), 0);
}

inline void printsAndExits(DapSession& session, const Program& program) {
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "print"));
    expectExit(run(session), 3);
    EXPECT_NE(session.console().find("out: hello"), std::string::npos);
    EXPECT_NE(session.console().find("err: hello"), std::string::npos);
}

inline void givesTheEnvironment(DapSession& session, const Program& program) {
    LaunchOptions launch = options(program, "env");
    launch.environment = {"DEBUG_FIXTURE_ENV=set here"};
    ASSERT_TRUE(session.launch(launch).ok);
    ASSERT_EQ(session.waitForStop().state, SessionState::Paused);
    expectExit(run(session), 0);
}

inline void saysWhatIsMissing(DapSession& session, const Program& program) {
    LaunchOptions launch = options(program, "");
    launch.exe = program.folder + "/nosuch";
    ASSERT_TRUE(session.launch(launch).ok);
    const Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Exited) << say(s);
    EXPECT_NE(s.error, "");
    EXPECT_FALSE(s.exitCode.has_value());
}

inline void startsOneWithASpaceInItsName(DapSession& session, const Program& program) {
    LaunchOptions launch = options(program, "print");
    launch.exe = program.folder + "/a copy";
    launch.args += " 'two words'";
    ASSERT_TRUE(session.launch(launch).ok);
    const Snapshot s = session.waitForStop();
    ASSERT_EQ(s.state, SessionState::Paused) << say(s) << session.console();
    expectExit(run(session), 3);
}

inline void listsThreads(DapSession& session, const Program& program) {
    ASSERT_TRUE(session.addBreakpoint(program.source(), lineOf("LOCALS")).ok);
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "threads"));
    const Snapshot s = run(session);
    ASSERT_EQ(s.stop.kind, StopKind::Breakpoint) << say(s);
    std::vector<ThreadInfo> threads;
    ASSERT_TRUE(session.threads(threads).ok);
    ASSERT_EQ(threads.size(), 2u);
    EXPECT_TRUE(threads[0].current);
    EXPECT_FALSE(threads[1].current);
    if (!program.mac) {
        EXPECT_EQ(threads[0].systemId, s.processId.value_or(0));
    }
    EXPECT_GT(threads[1].systemId, threads[0].systemId);
    ASSERT_TRUE(session.selectThread(threads[1].engineId).ok);
    EXPECT_NE(session.snapshot().stack.at(0).ip, s.stack.at(0).ip);
    EXPECT_FALSE(session.selectThread(4000000000u).ok);
    ASSERT_TRUE(session.selectThread(threads[0].engineId).ok);
    EXPECT_EQ(session.evaluate("sum").value, "7");
    session.terminate();
}

inline void opensACore(DapSession& session, const Program& program) {
    LaunchOptions launch;
    launch.host = "there";
    launch.core = program.folder + "/a core";
    std::uint32_t id = 0;
    ASSERT_TRUE(session.addBreakpoint(program.source(), lineOf("SUM"), &id).ok);
    ASSERT_TRUE(session.launch(launch).ok);
    Snapshot s = session.waitForStop();
    ASSERT_EQ(s.state, SessionState::Paused) << say(s) << session.console();
    EXPECT_EQ(s.stop.kind, StopKind::Exception);
    EXPECT_NE(s.stop.text.find("SIGSEGV"), std::string::npos) << s.stop.text;
    EXPECT_FALSE(s.processId.has_value()) << "it is no process any more";
    EXPECT_EQ(s.current.line, lineOf("CRASH")) << say(s) << session.console();
    EXPECT_EQ(s.current.file, program.source());
    EXPECT_EQ(s.stack.at(0).module, "target");
    std::vector<Variable> locals;
    ASSERT_TRUE(session.locals(locals).ok);
    ASSERT_NE(named(locals, "mode"), nullptr);
    EXPECT_NE(named(locals, "mode")->value.find("crash"), std::string::npos) << named(locals, "mode")->value;
    EXPECT_EQ(session.evaluate("argc").value, "2");
    std::vector<RegisterValue> registers;
    EXPECT_TRUE(session.registers(registers).ok);
    std::vector<std::uint8_t> bytes;
    EXPECT_TRUE(session.readMemory(s.stack.at(0).ip, 4, bytes).ok);
    EXPECT_EQ(bytes.size(), 4u);
    // Nothing runs, and nothing said yes to that.
    for (const Result& result : {session.resume(), session.stepOver(), session.stepInto(), session.stepOut()}) {
        EXPECT_FALSE(result.ok);
        EXPECT_NE(result.error.find("core dump"), std::string::npos) << result.error;
    }
    DataBreakpointSpec data;
    data.address = s.stack.at(0).ip;
    EXPECT_FALSE(session.addDataBreakpoint(data).ok);
    EXPECT_EQ(session.snapshot().state, SessionState::Paused);
    ASSERT_TRUE(session.removeBreakpoint(id).ok);
    session.terminate();
    s = session.snapshot();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_EQ(s.error, "");
    EXPECT_FALSE(s.exitCode.has_value());
    // The same session debugs a program again.
    ASSERT_NO_FATAL_FAILURE(begin(session, program, "print"));
    expectExit(run(session), 3);
}

inline void saysWhatIsNoCore(DapSession& session, const Program& program) {
    LaunchOptions launch;
    launch.core = "a core";
    EXPECT_FALSE(session.launch(launch).ok);
    launch.core = program.folder + "/x\nshell id";
    EXPECT_FALSE(session.launch(launch).ok);
    for (const char* name : {"/target.cpp", "/nosuch"}) {
        launch.core = program.folder + name;
        ASSERT_TRUE(session.launch(launch).ok);
        const Snapshot s = session.waitForStop();
        EXPECT_EQ(s.state, SessionState::Exited) << say(s);
        EXPECT_NE(s.error.find("core dump"), std::string::npos) << s.error;
    }
}

inline const std::vector<std::pair<std::string, std::function<void(DapSession&, const Program&)>>>& all() {
    static const std::vector<std::pair<std::string, std::function<void(DapSession&, const Program&)>>> list = {{"Inspects", inspects},
        {"RemembersWhatWasOpen", remembersWhatWasOpen}, {"Steps", steps}, {"Conditions", conditions}, {"Crashes", crashes}, {"Throws", throws},
        {"PrintsAndExits", printsAndExits}, {"GivesTheEnvironment", givesTheEnvironment}, {"SaysWhatIsMissing", saysWhatIsMissing}, {"StartsOneWithASpaceInItsName", startsOneWithASpaceInItsName}, {"ListsThreads", listsThreads},
        {"OpensACore", opensACore}, {"SaysWhatIsNoCore", saysWhatIsNoCore}};
    return list;
}

} // namespace dapscenarios
