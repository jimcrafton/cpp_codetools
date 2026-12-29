// Where source breakpoints end up: fixtures/debug_target/lines, and the DLL of debug_target.
#include "dbg/session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace dbg;
namespace fs = std::filesystem;

namespace {

uint32_t lineIn(const fs::path& file, const std::string& marker) {
    std::ifstream in(file);
    std::string text;
    uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    ADD_FAILURE() << "no " << marker << " in " << file;
    return 0;
}

const fs::path kDir = DEBUG_LINES_DIR;

struct Lines {
    DebugSession s;
    Snapshot snap;

    uint32_t add(const fs::path& file, uint32_t line) {
        uint32_t id = 0;
        EXPECT_TRUE(s.addBreakpoint(file, line, &id).ok);
        return id;
    }
    uint32_t add(const char* file, const char* marker) { return add(kDir / file, lineIn(kDir / file, marker)); }

    bool launch(const char* exe = DEBUG_LINES_EXE, const std::string& args = {}) {
        LaunchOptions o;
        o.exe = exe;
        o.args = args;
        if (!s.launch(o).ok) {
            return false;
        }
        snap = s.waitForStop();
        return snap.state == SessionState::Paused;
    }
    // On to the next stop: the function it is in, "" once the program ended.
    std::string next() {
        if (!s.resume().ok) {
            return "<can't resume>";
        }
        snap = s.waitForStop();
        return snap.state == SessionState::Paused && !snap.stack.empty() ? snap.stack[0].function : std::string();
    }
    BreakpointInfo info(uint32_t id) const {
        for (const BreakpointInfo& bp : snap.breakpoints) {
            if (bp.id == id) {
                return bp;
            }
        }
        return {};
    }
};

} // namespace

TEST(DebugLines, AFunctionInAHeaderStopsForEveryCppFile) {
    Lines t;
    const uint32_t id = t.add("shared.h", "MARK_INLINE");
    ASSERT_TRUE(t.launch()) << t.s.console();
    EXPECT_FALSE(t.info(id).pending);
    EXPECT_EQ(t.next(), "sharedInline");
    ASSERT_GE(t.snap.stack.size(), 2u);
    EXPECT_EQ(t.snap.stack[1].function, "one");
    EXPECT_EQ(t.snap.stop.breakpointId, id);
    EXPECT_EQ(t.next(), "sharedInline");
    EXPECT_EQ(t.snap.stack[1].function, "two");
    EXPECT_EQ(t.next(), "");
    EXPECT_EQ(t.snap.exitCode.value_or(99), 0u);
}

// A static function in a header and a template: code of its own per file and per type.
TEST(DebugLines, OneBreakpointCoversEveryAddressOfItsLine) {
    Lines t;
    const uint32_t perFile = t.add("perfile.h", "MARK_PER_FILE");
    const uint32_t generic = t.add("shared.h", "MARK_TEMPLATE");
    ASSERT_TRUE(t.launch()) << t.s.console();
    ASSERT_EQ(t.snap.breakpoints.size(), 2u);
    EXPECT_EQ(t.info(perFile).addresses.size(), 2u);
    EXPECT_EQ(t.info(generic).addresses.size(), 2u);
    std::vector<uint32_t> hits;
    std::vector<std::string> callers;
    while (!t.next().empty()) {
        hits.push_back(t.snap.stop.breakpointId);
        callers.push_back(t.snap.stack.at(1).function);
    }
    std::sort(hits.begin(), hits.end());
    EXPECT_EQ(hits, (std::vector<uint32_t>{perFile, perFile, generic, generic}));
    std::sort(callers.begin(), callers.end());
    EXPECT_EQ(callers, (std::vector<std::string>{"one", "one", "two", "two"}));
}

TEST(DebugLines, AnAddressIsNotABreakpointOfItsOwn) {
    Lines t;
    BreakpointSpec spec;
    spec.file = kDir / "perfile.h";
    spec.line = lineIn(spec.file, "MARK_PER_FILE");
    spec.hitCount = 2;
    uint32_t counted = 0;
    ASSERT_TRUE(t.s.addBreakpoint(spec, &counted).ok);
    ASSERT_TRUE(t.launch());
    // The second hit is at the other address.
    EXPECT_EQ(t.next(), "perFile");
    EXPECT_EQ(t.snap.stack.at(1).function, "two");
    EXPECT_EQ(t.next(), "");
}

TEST(DebugLines, AConditionIsCheckedAtEveryAddress) {
    Lines t;
    BreakpointSpec spec;
    spec.file = kDir / "perfile.h";
    spec.line = lineIn(spec.file, "MARK_PER_FILE");
    spec.condition = "value == 2";
    ASSERT_TRUE(t.s.addBreakpoint(spec).ok);
    ASSERT_TRUE(t.launch());
    EXPECT_EQ(t.next(), "perFile");
    EXPECT_EQ(t.snap.stack.at(1).function, "two");
    EXPECT_EQ(t.next(), "");
}

TEST(DebugLines, DisabledAndRemovedActOnEveryAddress) {
    Lines t;
    const uint32_t id = t.add("perfile.h", "MARK_PER_FILE");
    ASSERT_TRUE(t.s.setBreakpointEnabled(id, false).ok);
    const uint32_t two = t.add("main.cpp", "MARK_TWO");
    ASSERT_TRUE(t.launch());
    EXPECT_FALSE(t.info(id).enabled);
    EXPECT_EQ(t.info(id).addresses.size(), 2u);
    EXPECT_EQ(t.next(), "main");   // not in one()
    EXPECT_EQ(t.snap.stop.breakpointId, two);
    ASSERT_TRUE(t.s.setBreakpointEnabled(id, true).ok);
    EXPECT_EQ(t.next(), "perFile");
    ASSERT_TRUE(t.s.removeBreakpoint(id).ok);
    EXPECT_EQ(t.next(), "");
    EXPECT_FALSE(t.s.setBreakpointEnabled(id, true).ok);
}

TEST(DebugLines, TwoFilesWithOneNameAreToldApart) {
    Lines t;
    const uint32_t b = t.add("b/same.cpp", "MARK_SAME");
    ASSERT_TRUE(t.launch());
    EXPECT_EQ(t.info(b).addresses.size(), 1u);
    EXPECT_EQ(t.info(b).note, "");
    EXPECT_EQ(t.next(), "sameB");
    EXPECT_EQ(t.next(), "");

    Lines other;   // spelled another way
    std::string spelled = (kDir / "a" / ".." / "A" / "SAME.cpp").generic_string();
    other.add(fs::path(spelled), 3);
    ASSERT_TRUE(other.launch());
    EXPECT_EQ(other.next(), "sameA");
    EXPECT_EQ(other.next(), "");
}

TEST(DebugLines, APathNoModuleHasIsMatchedByNameAndSaysSo) {
    Lines t;
    const uint32_t one = t.add(fs::path("C:/elsewhere/one.cpp"), 5);
    const uint32_t b = t.add(fs::path("C:/elsewhere/b/same.cpp"), 3);   // the b folder fits better than a
    const uint32_t none = t.add(fs::path("C:/elsewhere/none.cpp"), 3);
    ASSERT_TRUE(t.launch());
    EXPECT_FALSE(t.info(one).pending);
    EXPECT_NE(t.info(one).note.find("file name only"), std::string::npos) << t.info(one).note;
    EXPECT_EQ(t.info(one).bound.file.filename(), "one.cpp");
    EXPECT_EQ(t.info(b).addresses.size(), 1u);
    EXPECT_TRUE(t.info(none).pending);
    EXPECT_EQ(t.next(), "one");
    EXPECT_EQ(t.next(), "sameB");
    EXPECT_EQ(t.next(), "");
}

TEST(DebugLines, ALineWithoutCodeMovesDownInItsFunction) {
    Lines t;
    const uint32_t comment = t.add("main.cpp", "MARK_BLANK");
    const uint32_t blank = t.add(kDir / "main.cpp", lineIn(kDir / "main.cpp", "MARK_BLANK") + 1);
    const uint32_t between = t.add("main.cpp", "MARK_BETWEEN");   // the next code is another function's
    ASSERT_TRUE(t.launch());
    const uint32_t code = lineIn(kDir / "main.cpp", "MARK_NEXT_CODE");
    EXPECT_EQ(t.info(comment).bound.line, code);
    EXPECT_EQ(t.info(comment).requested.line, lineIn(kDir / "main.cpp", "MARK_BLANK"));
    EXPECT_EQ(t.info(blank).bound.line, code);
    EXPECT_TRUE(t.info(between).pending);
    EXPECT_EQ(t.next(), "loop");
    EXPECT_EQ(t.snap.current.line, code);
}

TEST(DebugLines, AModuleLoadedAgainIsBoundAgain) {
    Lines t;
    const uint32_t id = t.add(DEBUG_FIXTURE_DLL_SOURCE, lineIn(DEBUG_FIXTURE_DLL_SOURCE, "MARK_DLL"));
    ASSERT_TRUE(t.launch(DEBUG_FIXTURE_EXE, "reload"));
    EXPECT_TRUE(t.info(id).pending);
    EXPECT_EQ(t.next(), "dll_work");
    EXPECT_FALSE(t.info(id).pending);
    EXPECT_EQ(t.next(), "dll_work");
    EXPECT_EQ(t.s.evaluate("x").value, "2");
    EXPECT_EQ(t.next(), "");
    EXPECT_EQ(t.snap.exitCode.value_or(99), 0u) << t.snap.error << t.s.console();
    EXPECT_TRUE(t.info(id).pending);
}

// A breakpoint that doesn't count (its condition is false) must not end a step over the call it is in.
TEST(DebugLines, AStepOverPassesABreakpointWhoseConditionIsFalse) {
    Lines t;
    t.add("main.cpp", "MARK_ONE");
    BreakpointSpec spec;
    spec.file = kDir / "perfile.h";
    spec.line = lineIn(spec.file, "MARK_PER_FILE");
    spec.condition = "value == 99";
    ASSERT_TRUE(t.s.addBreakpoint(spec).ok);
    ASSERT_TRUE(t.launch());
    ASSERT_EQ(t.next(), "main");
    ASSERT_TRUE(t.s.stepOver().ok);
    t.snap = t.s.waitForStop();
    ASSERT_EQ(t.snap.state, SessionState::Paused);
    EXPECT_EQ(t.snap.stop.kind, StopKind::Step);
    EXPECT_EQ(t.snap.current.line, lineIn(kDir / "main.cpp", "MARK_TWO"));
}

TEST(DebugLines, StepIntoALineWithTwoCallsGoesIntoTheFirstAndOutComesBack) {
    Lines t;
    t.add("main.cpp", "MARK_ONE");
    ASSERT_TRUE(t.launch());
    ASSERT_EQ(t.next(), "main");
    const auto step = [&t](Result (DebugSession::*how)()) {
        EXPECT_TRUE((t.s.*how)().ok);
        t.snap = t.s.waitForStop();
        return t.snap.stack.empty() ? std::string() : t.snap.stack[0].function;
    };
    EXPECT_EQ(step(&DebugSession::stepInto), "one");
    EXPECT_EQ(step(&DebugSession::stepOut), "main");
    EXPECT_EQ(t.snap.current.line, lineIn(kDir / "main.cpp", "MARK_ONE"));
}

TEST(DebugLines, SystemFramesAreExternal) {
    Lines t;
    t.add("main.cpp", "MARK_ONE");
    ASSERT_TRUE(t.launch());
    ASSERT_EQ(t.next(), "main");
    ASSERT_GE(t.snap.stack.size(), 3u);
    EXPECT_FALSE(t.snap.stack[0].external);
    EXPECT_EQ(t.snap.stack[0].language, "cpp");
    for (std::size_t i = 1; i < t.snap.stack.size(); ++i) {
        EXPECT_TRUE(t.snap.stack[i].external) << t.snap.stack[i].function;
    }
}
