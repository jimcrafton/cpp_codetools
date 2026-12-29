// bob programs under the debugger: bob's own tests/programs/debug, built with -g. Skipped without a bob checkout's bobc.
#include "dbg/bobruntime.h"
#include "dbg/service.h"
#include "dbg/session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <windows.h>

using namespace dbg;
namespace fs = std::filesystem;

namespace {

fs::path bobc() {
    for (const char* build : {"x64-release", "x64-debug"}) {
        const fs::path p = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        std::error_code ec;
        if (fs::exists(p, ec)) {
            return p;
        }
    }
    return {};
}

int run(const std::wstring& command) {
    STARTUPINFOW start = {};
    start.cb = sizeof start;
    PROCESS_INFORMATION process = {};
    std::wstring line = command;
    if (!::CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &process)) {
        return -1;
    }
    ::WaitForSingleObject(process.hProcess, 120000);
    DWORD code = static_cast<DWORD>(-1);
    ::GetExitCodeProcess(process.hProcess, &code);
    ::CloseHandle(process.hProcess);
    ::CloseHandle(process.hThread);
    return static_cast<int>(code);
}

class DebugBob : public ::testing::Test {
protected:
    DebugSession s;
    Snapshot snap;
    fs::path source;

    static fs::path outDir() { return fs::temp_directory_path() / ("cppdebug_bob_" + std::to_string(::GetCurrentProcessId())); }
    static void TearDownTestSuite() {
        std::error_code ec;
        fs::remove_all(outDir(), ec);
    }

    // Builds `file` with -g (once) and stops at its start.
    void start(const fs::path& file) {
        const fs::path compiler = bobc();
        std::error_code ec;
        source = file;
        if (compiler.empty() || !fs::exists(source, ec)) {
            GTEST_SKIP() << "no bobc in " << BOB_TEST_ROOT;
        }
        fs::create_directories(outDir(), ec);
        const fs::path exe = outDir() / (file.stem().string() + ".exe");
        if (!fs::exists(exe, ec)) {
            ASSERT_EQ(run(L"\"" + compiler.wstring() + L"\" -g \"" + source.wstring() + L"\" -o \"" + exe.wstring() + L"\""), 0);
        }
        LaunchOptions o;
        o.exe = exe;
        ASSERT_TRUE(s.launch(o).ok);
        snap = s.waitForStop();
        ASSERT_EQ(snap.state, SessionState::Paused) << snap.error;
    }
    void startProgram(const std::string& name) { start(fs::path(BOB_TEST_ROOT) / "tests" / "programs" / "debug" / (name + ".bob")); }
    void startText(const std::string& name, const std::string& text) {
        std::error_code ec;
        fs::create_directories(outDir(), ec);
        const fs::path file = outDir() / (name + ".bob");
        std::ofstream(file, std::ios::binary) << text;
        start(file);
    }

    // The line whose end is `# at: <mark>`.
    uint32_t at(const std::string& mark) {
        std::ifstream in(source);
        std::string text;
        uint32_t n = 0;
        while (std::getline(in, text)) {
            ++n;
            while (!text.empty() && isspace(static_cast<unsigned char>(text.back()))) {
                text.pop_back();
            }
            const std::string end = "# at: " + mark;
            if (text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0) {
                return n;
            }
        }
        ADD_FAILURE() << "no '# at: " << mark << "' in " << source;
        return 0;
    }
    uint32_t breakAt(const std::string& mark) {
        uint32_t id = 0;
        EXPECT_TRUE(s.addBreakpoint(source, at(mark), &id).ok);
        return id;
    }
    // Moves on, and says which function it stopped in ("" once it ended).
    std::string go(Result (DebugSession::*how)() = &DebugSession::resume) {
        EXPECT_TRUE((s.*how)().ok);
        snap = s.waitForStop();
        return snap.state == SessionState::Paused && !snap.stack.empty() ? snap.stack[0].function : std::string();
    }
    std::map<std::string, Variable> locals() {
        std::vector<Variable> vars;
        EXPECT_TRUE(s.locals(vars).ok);
        std::map<std::string, Variable> out;
        for (Variable& v : vars) {
            out[v.name] = v;
        }
        return out;
    }
    std::map<std::string, Variable> childrenOf(const Variable& v) {
        std::vector<Variable> kids;
        const Result r = s.children(v.expression, kids);
        EXPECT_TRUE(r.ok) << v.expression << ": " << r.error;
        std::map<std::string, Variable> out;
        for (Variable& kid : kids) {
            out[kid.name] = kid;
        }
        return out;
    }
};

} // namespace

TEST_F(DebugBob, BreaksInAMessageAndShowsItsName) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    breakAt("area");
    ASSERT_EQ(go(), "Shape>>areaOf:scale:") << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(snap.current.line, at("area"));
    ASSERT_GE(snap.stack.size(), 4u);
    EXPECT_EQ(snap.stack[0].language, "bob");
    EXPECT_EQ(snap.stack[1].function, "main");
    EXPECT_FALSE(snap.stack[1].external);
    // What starts the program is bob's, down to Windows.
    for (std::size_t i = 2; i < snap.stack.size(); ++i) {
        EXPECT_TRUE(snap.stack[i].external) << snap.stack[i].function;
    }
    std::vector<Variable> vars;
    ASSERT_TRUE(s.locals(vars).ok);
    ASSERT_FALSE(vars.empty());
    EXPECT_EQ(vars[0].name, "self");
    std::map<std::string, Variable> named = locals();
    EXPECT_EQ(named["size"].value, "(w = 3, h = 4)");
    EXPECT_NE(named["self"].value.find("Shape"), std::string::npos) << named["self"].value;
    EXPECT_EQ(childrenOf(named["self"])["label"].value, "\"box\"");
    EXPECT_EQ(s.evaluate("size.w * 2").value, "6");
}

TEST_F(DebugBob, ADeferBodyStopsOnEachWayOut) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    const uint32_t id = breakAt("defer");
    snap = s.snapshot();
    ASSERT_EQ(snap.breakpoints.size(), 1u);
    EXPECT_EQ(snap.breakpoints[0].addresses.size(), 2u);
    for (const char* n : {"1", "3"}) {
        ASSERT_EQ(go(), "pick:");
        EXPECT_EQ(snap.stop.breakpointId, id);
        EXPECT_EQ(snap.current.line, at("defer"));
        EXPECT_EQ(s.evaluate("n").value, n);
    }
    EXPECT_EQ(go(), "");
}

TEST_F(DebugBob, AOneLineMessageStopsOnceACall) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    breakAt("squared");
    ASSERT_EQ(go(), "int32>>squared");
    EXPECT_EQ(locals()["self"].value, "3");
    EXPECT_EQ(go(), "");
}

TEST_F(DebugBob, StepIntoASendLandsInTheMessage) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    breakAt("call");
    ASSERT_EQ(go(), "main");
    EXPECT_EQ(go(&DebugSession::stepInto), "Shape>>areaOf:scale:");
    EXPECT_EQ(snap.current.line, at("area")) << "the first statement: the header is only the prologue";
    std::map<std::string, Variable> vars = locals();
    EXPECT_EQ(vars["size"].value, "(w = 3, h = 4)");
    EXPECT_NE(vars["self"].value.find("Shape"), std::string::npos) << vars["self"].value;
    EXPECT_EQ(go(&DebugSession::stepOut), "main");
    EXPECT_EQ(snap.current.line, at("call"));
    // `named: Named := shape` only counts a reference: into goes to the next line, not into the runtime.
    EXPECT_EQ(go(&DebugSession::stepOver), "main");
    EXPECT_EQ(snap.current.line, at("call") + 1);
    EXPECT_EQ(go(&DebugSession::stepInto), "main");
    EXPECT_EQ(snap.current.line, at("call") + 2);
    // Through a protocol: its dispatch code has no lines.
    EXPECT_NE(go(&DebugSession::stepInto).find("label"), std::string::npos) << snap.stack[0].function;
}

TEST_F(DebugBob, ABreakpointOnAForHeaderStopsOnce) {
    startText("looping", "program looping, 0.1.0\n{\n    msg main -> int32 {\n        total := 0;\n"
                         "        for i in 1 to: 3 {   # at: header\n            total := total + i;   # at: body\n        }\n"
                         "        return total - 6;   # at: end\n    }\n}\n");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    breakAt("header");
    const uint32_t end = breakAt("end");
    ASSERT_EQ(go(), "main") << s.console();
    EXPECT_EQ(snap.current.line, at("header"));
    ASSERT_EQ(go(), "main");
    EXPECT_EQ(snap.current.line, at("end")) << "not again each time round";
    EXPECT_EQ(snap.stop.breakpointId, end);
    EXPECT_EQ(locals()["total"].value, "6");
}

TEST_F(DebugBob, StepOverABlockCallStaysInTheMessage) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    const uint32_t block = breakAt("block");
    ASSERT_EQ(go(), "main");
    EXPECT_TRUE(s.removeBreakpoint(block).ok);   // the block's own first line is this one too
    EXPECT_EQ(go(&DebugSession::stepOver), "main");
    EXPECT_GT(snap.current.line, at("more"));
    breakAt("early");
    ASSERT_EQ(go(), "pick:");
    EXPECT_EQ(go(&DebugSession::stepOver), "pick:");   // to the defer body on this way out
    EXPECT_EQ(snap.current.line, at("defer"));
    EXPECT_EQ(go(&DebugSession::stepOver), "pick:");
    EXPECT_EQ(go(&DebugSession::stepOut), "main");
}

TEST_F(DebugBob, SteppingOutOfMainRunsToTheEnd) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    breakAt("main return");
    ASSERT_EQ(go(), "main");
    EXPECT_EQ(go(&DebugSession::stepOut), "");
    EXPECT_EQ(snap.exitCode.value_or(99), 0u);
}

TEST_F(DebugBob, NatvisGivesBobsValues) {
    startProgram("debugNatvis");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    // The line that calls look: with everything set.
    std::ifstream in(source);
    std::string text;
    uint32_t line = 0;
    uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find("self look:") != std::string::npos) {
            line = n;
        }
    }
    ASSERT_NE(line, 0u);
    ASSERT_TRUE(s.addBreakpoint(source, line).ok);
    ASSERT_EQ(go(), "main");
    std::map<std::string, Variable> vars = locals();
    EXPECT_EQ(vars["inlined"].value, "\"short\"");
    EXPECT_EQ(vars["full"].value, "{count = 3}");
    EXPECT_EQ(vars["maybe"].value, "6");
    EXPECT_EQ(vars["nothing"].value, "nil");
    EXPECT_EQ(vars["circle"].value, "circle: (radius = 2.500000)");
    EXPECT_NE(vars["animal"].value.find("Puppy"), std::string::npos) << vars["animal"].value;   // declared Animal
    // Expanding: an element, a field of a subclass, a field named like a C++ keyword, Natvis' own items.
    EXPECT_EQ(childrenOf(vars["words"])["[1]"].value, "\"two\"");
    std::map<std::string, Variable> animal = childrenOf(vars["animal"]);
    ASSERT_EQ(animal["owner"].value, "\"Bo\"");
    EXPECT_EQ(childrenOf(animal["owner"])["[count]"].value, "2");
    std::map<std::string, Variable> odd = childrenOf(vars["odd"]);
    EXPECT_EQ(s.evaluate(odd["short"].expression).value.rfind("65", 0), 0u) << odd["short"].expression;
    EXPECT_FALSE(childrenOf(childrenOf(vars["inlined"])["[bytes]"]).empty());
}

TEST_F(DebugBob, AFailedCheckStopsAtItsLine) {
    startProgram("debugTraps");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    ASSERT_EQ(go(), "bobContractFailed") << s.console();
    EXPECT_EQ(snap.stop.kind, StopKind::Trap);
    EXPECT_EQ(snap.stop.text, "check failed in 'half:': n > 9") << snap.stop.text;
    EXPECT_EQ(snap.selectedFrame, 1u);
    ASSERT_GE(snap.stack.size(), 2u);
    EXPECT_TRUE(snap.stack[0].external);
    EXPECT_EQ(snap.stack[1].function, "half:");
    EXPECT_EQ(snap.current.line, at("trap"));
    EXPECT_EQ(s.evaluate("n").value, "5");   // the scope is the message's
    EXPECT_EQ(go(), "");
}

TEST_F(DebugBob, ATrapSaysWhatWentWrongUnlessTurnedOff) {
    const std::string program = "program trapping, 0.1.0\n{\n    msg add: (a: int32) -> int32 {\n        double := a;\n"
                                "        return double + 1;   # at: overflow\n    }\n\n    msg main -> int32 {\n"
                                "        return self add: 2147483647;\n    }\n}\n";
    startText("trapping", program);
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    ASSERT_EQ(go(), "bobRuntimeTrap");
    EXPECT_EQ(snap.stop.kind, StopKind::Trap);
    EXPECT_EQ(snap.stop.text, "integer overflow");
    EXPECT_FALSE(s.evaluate("bobTrapReasonCount").value.empty()) << "the program has the texts";
    EXPECT_EQ(snap.stack.at(snap.selectedFrame).function, "add:");
    EXPECT_EQ(snap.current.line, at("overflow"));
    std::map<std::string, Variable> vars = locals();
    EXPECT_EQ(vars["double"].value, "2147483647");
    EXPECT_EQ(s.evaluate(vars["double"].expression).value, "2147483647") << vars["double"].expression;
    s.terminate();

    ExceptionPolicy policy;
    policy.breakOnBobTraps = false;
    s.setExceptionPolicy(policy);
    startText("trapping", program);
    EXPECT_EQ(go(), "");
}

// The same through the MCP tools (and codetools.debug_* in Python, which are these).
TEST_F(DebugBob, TheDebugToolsShowBobsNamesAndValues) {
    startProgram("debugShapes");
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    DebugService service(s);
    const auto call = [&service](const std::string& name, const std::string& args) { return toJsonText(service.callText(name, args).doc()); };
    const std::string file = "{\"file\": \"" + source.generic_string() + "\", \"line\": ";
    EXPECT_NE(call("debug_set_breakpoint", file + std::to_string(at("defer")) + "}").find("\"addresses\":2"), std::string::npos);
    call("debug_set_breakpoint", file + std::to_string(at("area")) + "}");
    const std::string stop = call("debug_continue", "{}");
    EXPECT_NE(stop.find("\"function\":\"Shape>>areaOf:scale:\""), std::string::npos) << stop;
    EXPECT_NE(stop.find("\"language\":\"bob\""), std::string::npos) << stop;
    const std::string locals = call("debug_locals", "{\"depth\": 2}");
    EXPECT_NE(locals.find("(w = 3, h = 4)"), std::string::npos) << locals;
    EXPECT_NE(locals.find("\\\"box\\\""), std::string::npos) << locals;   // self's label, one level down
    EXPECT_NE(call("debug_enable_breakpoint", "{\"id\": 1, \"enabled\": false}").find("\"ok\":true"), std::string::npos);
    EXPECT_NE(call("debug_list_breakpoints", "{}").find("\"enabled\":false"), std::string::npos);
}

// The copy for older programs: the runtime's table starts with it (new reasons go at the end).
TEST(DebugBobTraps, TheTextsAreTheRuntimes) {
    std::ifstream in(fs::path(BOB_TEST_ROOT) / "src" / "runtime" / "core" / "trap.cpp");
    if (!in) {
        GTEST_SKIP() << "no bob checkout";
    }
    std::stringstream all;
    all << in.rdbuf();
    const std::string text = all.str();
    const std::size_t table = text.find("bobTrapReasonText[] = {");
    ASSERT_NE(table, std::string::npos);
    const std::size_t end = text.find("};", table);
    std::vector<std::string> theirs;
    for (std::size_t i = text.find('"', table); i < end; i = text.find('"', i + 1)) {
        const std::size_t close = text.find('"', i + 1);
        theirs.push_back(text.substr(i + 1, close - i - 1));
        i = close;
    }
    ASSERT_FALSE(theirs.empty());
    EXPECT_EQ(theirs.front(), "unknown trap");
    std::size_t count = 0;
    for (std::int32_t i = 1; bobTrapText(i).rfind("trap reason", 0) != 0; ++i, ++count) {
        ASSERT_LT(static_cast<std::size_t>(i), theirs.size());
        EXPECT_EQ(bobTrapText(i), theirs[static_cast<std::size_t>(i)]);
    }
    EXPECT_GT(count, 30u);
}
