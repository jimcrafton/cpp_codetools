// remote::debugSession() with a bob program built here with bobc --target=linux -g: breakpoints by our files, and bob's values as bob shows them.
// With the real agent, gdb and lldb-dap in WSL.
#include "remotehost.h"
#include "tempfolder.h"

#include <remote/debuggers.h>
#include <remote/elf.h>
#include <remote/push.h>
#include <remote/work.h>

#include <build/session.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace remote;
using namespace remotehost;
namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kGreetLine = 6;
constexpr std::uint32_t kStopLine = 20;

const char* const kGreet = R"(module greet, 1.0.0
{
    interface {
        msg twice: (n: int64) -> int64 {
            m := n * 2;
            return m;
        }
    }
}
)";

const char* const kShapes = R"(program shapes, 0.1.0
import greet, 1.0;
{
    class Animal {
        public {
            legs: int32 := 4;
            title: string := "";
        }
    }

    msg main: (args: array) -> int32 {
        name := "fido the dog";
        numbers: array of: int32 := [10, 20, 30];
        pet: Animal;
        pet title := name;
        pets: array of: Animal := [pet];
        twice := greet twice: 21;
        Console printLine: name + twice printString;
        Console printLine: (numbers at: 0) printString + (pets at: 0) title;
        return 7;
    }
}
)";

const std::atomic<bool> kNever{false};

// What a variable shows, with what is in it: lldb-dap has an object's fields in the value, gdb's DAP as children.
std::string shown(dbg::DapSession& session, const std::vector<dbg::Variable>& all, const std::string& name) {
    const auto found = std::find_if(all.begin(), all.end(), [&name](const dbg::Variable& v) { return v.name == name; });
    if (found == all.end()) {
        return "(no " + name + ")";
    }
    std::string out = found->value;
    std::vector<dbg::Variable> inside;
    if (found->hasChildren && session.children(found->expression, inside).ok) {
        for (const dbg::Variable& v : inside) {
            out += " | " + v.name + " = " + v.value;
        }
    }
    return out;
}

} // namespace

class RemoteBobDebug : public testing::TestWithParam<const char*> {
protected:
    static void SetUpTestSuite() {
        const fs::path root = fs::path(BOB_LINUX_TEST_ROOT) / "out" / "build";
        if (!hasProgram() || !fs::exists(root / "x64-release" / "bin" / "bobc.exe") || !fs::exists(root / "linux-release" / "lib" / "bobDebug.py")) {
            return;
        }
        project_ = new TempFolder("Bob Shapes");
        project_->write("bob.json5", "{ bobc: \"" + (root / "x64-release" / "bin" / "bobc.exe").generic_u8string() + "\", modules: [\"lib\"], targets: [{ name: \"shapes\", main: \"shapes.bob\", system: \"linux\" }] }");
        project_->write("lib/greet.bob", kGreet);
        project_->write("shapes.bob", kShapes);
        build::BuildSession session;
        session.setFolder(project_->path());
        std::string error;
        ASSERT_TRUE(session.start(build::Action::Build, "shapes", error)) << error;
        ASSERT_TRUE(session.waitIdle(std::chrono::seconds(60)));
        std::size_t next = 0;
        std::string said;
        for (const std::string& line : session.output(session.status().firstLine, next)) {
            said += line + "\n";
        }
        ASSERT_TRUE(session.status().succeeded) << said;
        exe_ = session.outputOf("shapes");
    }
    static void TearDownTestSuite() {
        delete project_;
        project_ = nullptr;
        exe_.clear();
    }

    void SetUp() override {
        if (exe_.empty()) {
            GTEST_SKIP() << "no WSL, or no bobc with -g for Linux under " << BOB_LINUX_TEST_ROOT;
        }
        const std::string name = GetParam();
        debugger_.adapter = name == "gdb" ? dbg::DapSession::Adapter::Gdb : dbg::DapSession::Adapter::Lldb;
        debugger_.program = name == "gdb" ? wsl("command -v gdb") : home_.folder() + "/lldb-dap";
        if (name != "gdb") {
            // The unpacked lldb needs its libraries.
            const std::string version = name.substr(5);
            const std::string lldb = wsl("printf %s ~/.cache/codetools-tests/lldb/" + version + "/usr/lib");
            if (wsl("test -x " + lldb + "/llvm-" + version + "/bin/lldb-dap && echo yes") != "yes") {
                debugger_.program.clear();
            } else {
                wsl("printf '%s\\n' '#!/bin/sh' 'export LD_LIBRARY_PATH=" + lldb + "/x86_64-linux-gnu:" + lldb + "/llvm-" + version + "/lib PYTHONPATH=" + lldb + "/python3/dist-packages:" +
                    lldb + "/llvm-" + version + "/lib/python3/dist-packages' 'exec " + lldb + "/llvm-" + version + "/bin/lldb-dap' > " + debugger_.program + " && chmod +x " + debugger_.program);
            }
        }
        if (debugger_.program.empty()) {
            GTEST_SKIP() << "no " << name << " in WSL";
        }
        program_ = readProgram(exe_);
        ASSERT_TRUE(program_);
        ASSERT_NE(program_->bobScript.find("gdb"), std::string::npos);
        host_ = std::make_unique<Connected>(wslHost(), home_.folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
        work_ = home_.folder() + "/.codetools/work/proj";
        ASSERT_EQ(push(*host_, "run/shapes", {{"shapes", exe_, true}}), "");
        script_.write("bobDebug.py", program_->bobScript);
        ASSERT_EQ(push(*host_, "debug/bob", {{"bobDebug.py", script_.path() / "bobDebug.py", false}}), "");
    }

    std::string push(Connected& host, const std::string& area, const std::vector<LocalFile>& files) {
        return remote::push(host.agent, "proj", area, files, sums_, kNever, {}).error;
    }

    std::unique_ptr<dbg::DapSession> session(const fs::path& folder) {
        DebugPlace place;
        place.cwd = home_.folder();
        place.map.emplace(folder, work_ + "/src");
        place.builtFrom = recordedFolder(exe_, folder);
        place.workFolder = work_;
        place.bobScript = work_ + "/debug/bob/bobDebug.py";
        return debugSession(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent), debugger_, place);
    }

    dbg::Snapshot start(dbg::DapSession& session, const std::string& exe) {
        dbg::LaunchOptions options;
        options.host = "Here";
        options.exe = fs::u8path(exe);
        options.cwd = fs::u8path(work_ + "/run/shapes");
        const dbg::Result launched = session.launch(options);
        EXPECT_TRUE(launched.ok) << launched.error;
        const dbg::Snapshot first = session.waitForStop();
        EXPECT_EQ(first.state, dbg::SessionState::Paused) << first.error << session.console();
        EXPECT_EQ(first.stop.kind, dbg::StopKind::InitialBreak);
        return next(session);
    }

    static dbg::Snapshot next(dbg::DapSession& session) {
        EXPECT_TRUE(session.resume().ok);
        return session.waitForStop();
    }

    // A breakpoint in the module and one in the program, what is shown there, and the end.
    void stopsAndShows(const fs::path& folder) {
        const fs::path main = folder / "shapes.bob";
        const fs::path greet = folder / "lib" / "greet.bob";
        const std::unique_ptr<dbg::DapSession> session = this->session(folder);
        ASSERT_TRUE(session->addBreakpoint(greet, kGreetLine).ok);
        ASSERT_TRUE(session->addBreakpoint(main, kStopLine).ok);
        dbg::Snapshot s = start(*session, work_ + "/run/shapes/shapes");
        ASSERT_EQ(s.stop.kind, dbg::StopKind::Breakpoint) << s.error << session->console();
        EXPECT_EQ(s.current.file, greet);
        EXPECT_EQ(s.current.line, kGreetLine);
        ASSERT_GE(s.stack.size(), 2u);
        EXPECT_EQ(s.stack[1].where.file, main);
        EXPECT_EQ(s.stack[0].language, "bob");
        s = next(*session);
        ASSERT_EQ(s.stop.kind, dbg::StopKind::Breakpoint) << s.error << session->console();
        EXPECT_EQ(s.current.file, main);
        EXPECT_EQ(s.current.line, kStopLine);

        std::vector<dbg::Variable> locals;
        ASSERT_TRUE(session->locals(locals).ok);
        const std::string name = shown(*session, locals, "name");
        const std::string numbers = shown(*session, locals, "numbers");
        const std::string pet = shown(*session, locals, "pet");
        std::cout << "  name: " << name << "\n  numbers: " << numbers << "\n  pet: " << pet << "\n";
        EXPECT_NE(name.find("\"fido the dog\""), std::string::npos) << name << "\n" << session->console();
        EXPECT_NE(numbers.find("count = 3"), std::string::npos) << numbers;
        for (const char* item : {"10", "20", "30"}) {
            EXPECT_NE(numbers.find(item), std::string::npos) << numbers;
        }
        EXPECT_NE(pet.find("Animal"), std::string::npos) << pet;
        EXPECT_NE(pet.find("legs = 4"), std::string::npos) << pet;
        EXPECT_NE(pet.find("title = \"fido the dog\""), std::string::npos) << pet;
        std::vector<dbg::Variable> pets;
        ASSERT_TRUE(session->children("pets", pets).ok);
        ASSERT_EQ(pets.size(), 1u);
        EXPECT_NE(shown(*session, pets, "[0]").find("legs = 4"), std::string::npos) << shown(*session, pets, "[0]");
        EXPECT_NE(session->evaluate("name").value.find("\"fido the dog\""), std::string::npos) << session->evaluate("name").value;

        s = next(*session);
        EXPECT_EQ(s.state, dbg::SessionState::Exited) << s.error;
        EXPECT_EQ(s.exitCode.value_or(0), 7u);
    }

    static inline TempFolder* project_ = nullptr;
    static inline fs::path exe_;
    Home home_;
    TempFolder script_{"bob-script"};
    SumCache sums_;
    HostDebugger debugger_;
    std::optional<Program> program_;
    std::string work_;
    std::unique_ptr<Connected> host_;   // ends first
};

// A file of the same name lies in the debugger's own folder: gdb looks there for one it can't find.
TEST_P(RemoteBobDebug, StopsInOurFilesWithoutTheSourcesThere) {
    wsl("echo other > " + home_.folder() + "/shapes.bob; mkdir " + home_.folder() + "/lib; echo other > " + home_.folder() + "/greet.bob");
    stopsAndShows(project_->path());
}

TEST_P(RemoteBobDebug, StopsInOurFilesWithTheSourcesPushed) {
    ASSERT_EQ(push(*host_, kSourceArea, {{"shapes.bob", project_->path() / "shapes.bob", false}, {"lib/greet.bob", project_->path() / "lib" / "greet.bob", false}}), "");
    stopsAndShows(project_->path());
}

// The debuggers compare capitals, and Windows doesn't: the folder may have been opened as d:\code\App, and the program built in D:\Code\app.
TEST_P(RemoteBobDebug, StopsInOurFilesWithOtherCapitalsInTheFolder) {
    std::string folder = project_->path().generic_u8string();
    for (char& c : folder) {
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    EXPECT_EQ(recordedFolder(exe_, fs::u8path(folder)), project_->path().generic_u8string());
    stopsAndShows(fs::u8path(folder).make_preferred());
}

// The IDE knows only that the folder is a bob project: the names are ours all the same, and gdb has the script from the program.
TEST_P(RemoteBobDebug, ACoreDumpOpensOurFile) {
    wsl("cd " + home_.folder() + " && gdb -q -batch -ex 'break shapes.bob:" + std::to_string(kStopLine) + "' -ex run -ex 'generate-core-file " + home_.folder() + "/core' " +
        work_ + "/run/shapes/shapes > made.txt 2>&1 < /dev/null");
    ASSERT_EQ(wsl("test -s " + home_.folder() + "/core && echo yes"), "yes") << wsl("cat " + home_.folder() + "/made.txt");
    DebugPlace place;
    place.cwd = home_.folder();
    place.map.emplace(project_->path(), work_ + "/src");
    place.builtFrom = project_->path().generic_u8string();
    place.workFolder = work_;
    const std::unique_ptr<dbg::DapSession> session = debugSession(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent), debugger_, place);
    dbg::LaunchOptions options;
    options.host = "Here";
    options.core = home_.folder() + "/core";
    ASSERT_TRUE(session->launch(options).ok);
    const dbg::Snapshot s = session->waitForStop();
    ASSERT_EQ(s.state, dbg::SessionState::Paused) << s.error << session->console();
    EXPECT_EQ(s.current.file, project_->path() / "shapes.bob");
    EXPECT_EQ(s.current.line, kStopLine);
    if (debugger_.adapter == dbg::DapSession::Adapter::Gdb) {
        std::vector<dbg::Variable> locals;
        ASSERT_TRUE(session->locals(locals).ok);
        EXPECT_EQ(shown(*session, locals, "name"), "\"fido the dog\"");
    }
}

// Only the work folder is trusted: the same program elsewhere is debugged, and the script in it isn't run.
TEST_P(RemoteBobDebug, GdbRunsNoScriptFromElsewhere) {
    if (debugger_.adapter != dbg::DapSession::Adapter::Gdb) {
        GTEST_SKIP() << "gdb only";
    }
    wsl("cp " + work_ + "/run/shapes/shapes " + home_.folder() + "/shapes");
    const std::unique_ptr<dbg::DapSession> session = this->session(project_->path());
    ASSERT_TRUE(session->addBreakpoint(project_->path() / "shapes.bob", kStopLine).ok);
    const dbg::Snapshot s = start(*session, home_.folder() + "/shapes");
    ASSERT_EQ(s.stop.kind, dbg::StopKind::Breakpoint) << s.error;
    std::vector<dbg::Variable> locals;
    ASSERT_TRUE(session->locals(locals).ok);
    EXPECT_EQ(shown(*session, locals, "numbers").find("count = 3}"), std::string::npos) << shown(*session, locals, "numbers");
    EXPECT_EQ(shown(*session, locals, "name").rfind("\"fido", 0), std::string::npos) << shown(*session, locals, "name");
}

INSTANTIATE_TEST_SUITE_P(Wsl, RemoteBobDebug, testing::Values("lldb-23", "lldb-20", "gdb"), [](const testing::TestParamInfo<const char*>& info) {
    std::string name = info.param;
    name.erase(std::remove(name.begin(), name.end(), '-'), name.end());
    return name;
});
