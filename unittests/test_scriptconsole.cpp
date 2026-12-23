// The embedded interpreter and the console engine (src/scripting), from curvy's tests/test_scriptconsole.cpp.

#include <scripting/scriptconsole.h>

#include "scriptmoduleinternal.h"

#include <gtest/gtest.h>

#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

using scripting::ScriptConsole;
using scripting::ScriptContext;
using scripting::ScriptResult;
namespace fs = std::filesystem;

namespace {

// One per process, as in the IDE.
ScriptConsole& console() {
    static ScriptConsole shared{fs::path(PYTHON_HOME_DIR)};
    return shared;
}

// Runs `code`, and cancels it from another thread after `delayMs`.
ScriptResult runAndCancel(const std::string& code, int delayMs = 150) {
    std::thread canceller([delayMs] {
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        console().cancel();
    });
    ScriptResult result = console().run(code);
    canceller.join();
    return result;
}

}  // namespace

TEST(ScriptConsole, RunsStatementsAndCapturesPrint) {
    const ScriptResult result = console().run("print(1+1)");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.output, "2\n");
}

TEST(ScriptConsole, AnExpressionPrintsItsValueAndNamesPersist) {
    EXPECT_TRUE(console().run("answer = 6 * 7").ok);
    EXPECT_EQ(console().run("answer").output, "42\n");
}

TEST(ScriptConsole, AScriptErrorIsReportedNotThrown) {
    const ScriptResult result = console().run("1 / 0");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("ZeroDivisionError"), std::string::npos) << result.error;
    EXPECT_TRUE(console().run("print('still alive')").ok);
}

TEST(ScriptConsole, ASyntaxErrorIsReportedOnce) {
    const ScriptResult result = console().run("x = (1,");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("SyntaxError"), std::string::npos) << result.error;
    EXPECT_EQ(result.error.find("During handling"), std::string::npos) << result.error;
}

TEST(ScriptConsole, SysExitIsANormalEndUnlessItGivesAnError) {
    EXPECT_TRUE(console().run("import sys\nprint('a')\nsys.exit()").ok);
    EXPECT_TRUE(console().run("import sys\nsys.exit(0)").ok);
    const ScriptResult failed = console().run("import sys\nsys.exit(3)");
    EXPECT_FALSE(failed.ok);
    EXPECT_NE(failed.error.find("SystemExit"), std::string::npos) << failed.error;
}

TEST(ScriptConsole, InputRaisesInsteadOfWaiting) {
    EXPECT_FALSE(console().run("input('name? ')").ok);
}

TEST(ScriptConsole, ArgsIsWhatTheContextHas) {
    EXPECT_EQ(console().run("print(args)").output, "[]\n");
    ScriptContext context;
    context.arguments = {"a.txt", "two words", "\xC3\xBC"};
    const ScriptResult result = console().run("print(len(args), args[1], args[2] == '\\u00fc')", context);
    EXPECT_EQ(result.output, "3 two words True\n") << result.error;
    EXPECT_EQ(console().run("print(args)").output, "[]\n");
}

TEST(ScriptConsole, CheckSyntaxNamesTheFirstErrorWithoutRunningAnything) {
    EXPECT_TRUE(console().run("syntaxProbe = 1").ok);
    EXPECT_FALSE(console().checkSyntax("x = 1\nfor i in range(3):\n    print(i)\n").has_value());

    const auto problem = console().checkSyntax("syntaxProbe = 2\nx = (1,\ny = 3 +\n");
    ASSERT_TRUE(problem.has_value());
    EXPECT_GE(problem->line, 2u);
    EXPECT_FALSE(problem->message.empty());
    EXPECT_EQ(console().run("print(syntaxProbe)").output, "1\n") << "nothing of the checked code ran";

    const auto indent = console().checkSyntax("def f():\nreturn 1\n");
    ASSERT_TRUE(indent.has_value());
    EXPECT_EQ(indent->line, 2u);
    EXPECT_NE(indent->message.find("indent"), std::string::npos) << indent->message;
}

TEST(ScriptConsole, OnlyTheEndOfALongOutputIsKept) {
    const ScriptResult result = console().run("for i in range(100000):\n    print('line', i)");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_LE(result.output.size(), ScriptConsole::kMaxOutput + 8);
    EXPECT_EQ(result.output.rfind("...\nline ", 0), 0u) << result.output.substr(0, 40);
    EXPECT_EQ(result.output.substr(result.output.size() - 11), "line 99999\n");
    EXPECT_EQ(console().run("print('short')").output, "short\n");
}

TEST(ScriptConsole, CancelStopsALoopThatNeverEnds) {
    const ScriptResult result = runAndCancel("while True:\n    pass");
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.cancelled);
    EXPECT_FALSE(result.timedOut);
    EXPECT_NE(result.error.find("cancelled"), std::string::npos) << result.error;
    EXPECT_EQ(console().run("print('fine')").output, "fine\n");
}

TEST(ScriptConsole, AnExceptExceptionClauseCannotSwallowACancel) {
    const ScriptResult result = runAndCancel("try:\n    while True:\n        pass\nexcept Exception:\n    print('swallowed')");
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(result.output.find("swallowed"), std::string::npos);
}

TEST(ScriptConsole, ALateCancelDoesNotHitTheNextRun) {
    console().cancel();
    for (int i = 0; i < 20; ++i) {
        const ScriptResult result = runAndCancel("pass", 0);
        EXPECT_TRUE(result.ok || result.cancelled);
        EXPECT_TRUE(console().run("x = 1").ok);
    }
}

TEST(ScriptConsole, TheTimeLimitStopsARunAndSaysSo) {
    console().setTimeout(std::chrono::seconds(1));
    const ScriptResult result = console().run("while True:\n    pass");
    console().setTimeout(std::chrono::seconds(0));
    EXPECT_TRUE(result.cancelled);
    EXPECT_TRUE(result.timedOut);
    EXPECT_NE(result.error.find("longer than 1 seconds"), std::string::npos) << result.error;
    EXPECT_TRUE(console().run("print('fine')").ok);
}

TEST(ScriptConsole, FindPythonHomePrefersTheBundleNextToTheExe) {
    const fs::path root = fs::temp_directory_path() / ("cpptools_python_home_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
    fs::remove_all(root);
    fs::create_directories(root / "claude" / "python" / "Lib");
    const fs::path development = "D:/dev/python";
    EXPECT_EQ(scripting::findPythonHome(root, development), development) << "a python folder without a standard library is not a bundle";
    std::ofstream(root / "claude" / "python" / "Lib" / "os.py") << "";
    EXPECT_EQ(scripting::findPythonHome(root, development), root / "claude" / "python");
    EXPECT_EQ(scripting::findPythonHome(root / "elsewhere", development), development);
    EXPECT_EQ(scripting::findPythonHome({}, development), development);
    fs::remove_all(root);
}

TEST(ScriptConsole, TheInterpreterIsTheBundledOneAndIsolated) {
    EXPECT_EQ(console().version(), "3.13.18");
    const ScriptResult home = console().run("import sys\nprint(sys.prefix, end='')");
    EXPECT_EQ(fs::path(home.output).lexically_normal().make_preferred(), fs::path(PYTHON_HOME_DIR).lexically_normal().make_preferred());
    EXPECT_EQ(console().run("import sys\nprint(sys.flags.isolated, any('site-packages' in p for p in sys.path))").output, "1 False\n");
    EXPECT_FALSE(console().run("import claude_agent_sdk").ok) << "the sidecar's packages are not the scripts'";
    // Extension modules from DLLs/.
    const ScriptResult modules = console().run("import json, sqlite3, ssl, ctypes\nprint(json.dumps([1]))");
    EXPECT_EQ(modules.output, "[1]\n") << modules.error;
}

namespace {

// What the IDE's run loop does for the console: tasks posted from the script's thread run on the test (main) thread when it
// pumps.
class MainQueue : public scripting::ScriptConsoleHost {
public:
    void postToMainThread(std::function<void()> task) override {
        std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(task));
    }
    void scriptFinished(const ScriptResult& ended) override {
        result = ended;
        finished = true;
    }

    bool pump() {
        std::deque<std::function<void()>> batch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            batch.swap(tasks_);
        }
        for (auto& task : batch) {
            task();
        }
        return !batch.empty();
    }

    bool pumpUntil(const std::function<bool()>& done, std::chrono::seconds limit = std::chrono::seconds(10)) {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            if (!pump()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return true;
    }

    ScriptResult result;
    bool finished = false;

private:
    std::mutex mutex_;
    std::deque<std::function<void()>> tasks_;
};

class BackgroundScript : public ::testing::Test {
protected:
    void SetUp() override { console().setHost(&queue_); }
    void TearDown() override {
        ASSERT_TRUE(console().abort());
        console().setHost(nullptr);
    }

    bool start(const std::string& code) {
        queue_.finished = false;
        return console().runInBackground(code);
    }
    ScriptResult runToEnd(const std::string& code) {
        EXPECT_TRUE(start(code));
        EXPECT_TRUE(queue_.pumpUntil([&] { return queue_.finished; }));
        return queue_.result;
    }

    MainQueue queue_;
};

// A stand-in for a PY-1 binding: which thread its members run on.
struct Probe {
    std::thread::id main = std::this_thread::get_id();
    int calls = 0;
    bool onMain() {
        ++calls;
        return std::this_thread::get_id() == main;
    }
    void fail() { throw std::out_of_range("nothing there"); }
};

Probe& probe() {
    static Probe* made = [] {
        auto* object = new Probe();   // Python refers to it until the process ends
        console();
        pybind11::module_ module = pybind11::module_::import("codetools");
        pybind11::class_<Probe> cls(module, "_Probe");
        cls.def("on_main", &Probe::onMain).def("fail", &Probe::fail).def_property_readonly("on_main_too", &Probe::onMain);
        scripting::detail::guardClass(cls);
        module.attr("_probe") = pybind11::cast(object, pybind11::return_value_policy::reference);
        return object;
    }();
    return *made;
}

}  // namespace

TEST_F(BackgroundScript, TheResultArrivesOnTheMainThreadThroughTheHost) {
    EXPECT_EQ(runToEnd("print('hello')").output, "hello\n");
    EXPECT_EQ(runToEnd("6 * 7").output, "42\n");
    EXPECT_FALSE(console().running());
    EXPECT_NE(runToEnd("1 / 0").error.find("ZeroDivisionError"), std::string::npos);
}

TEST(ScriptConsole, WithoutAHostNothingRunsInTheBackground) {
    EXPECT_FALSE(console().runInBackground("pass"));
}

TEST_F(BackgroundScript, GuardedCallsRunOnTheMainThread) {
    probe();
    const ScriptResult result = runToEnd("print(codetools._probe.on_main(), codetools._probe.on_main_too)");
    EXPECT_EQ(result.output, "True True\n") << result.error;
    const ScriptResult raised = runToEnd("try:\n    codetools._probe.fail()\nexcept IndexError as e:\n    print('caught', e)");
    EXPECT_EQ(raised.output, "caught nothing there\n") << raised.error;
}

TEST_F(BackgroundScript, TheMainThreadStaysFreeWhileTheScriptRuns) {
    ASSERT_TRUE(start("import time\ntime.sleep(0.3)"));
    EXPECT_TRUE(console().running());
    int turns = 0;
    EXPECT_TRUE(queue_.pumpUntil([&] {
        ++turns;
        return queue_.finished;
    }));
    EXPECT_GT(turns, 10) << "the caller was blocked by the script";
}

TEST_F(BackgroundScript, OutputAndProgressCanBeReadWhileItRuns) {
    ASSERT_TRUE(start("codetools.progress(0.5, 'half way')\nprint('partial')\nimport time\ntime.sleep(0.5)"));
    EXPECT_TRUE(queue_.pumpUntil([&] { return console().outputSoFar() == "partial\n" || queue_.finished; }));
    EXPECT_FALSE(queue_.finished);
    EXPECT_FLOAT_EQ(console().progress().fraction, 0.5f);
    EXPECT_EQ(console().progress().message, "half way");
    EXPECT_TRUE(queue_.pumpUntil([&] { return queue_.finished; }));
}

TEST_F(BackgroundScript, OnlyOneScriptRunsAtATime) {
    ASSERT_TRUE(start("import time\ntime.sleep(0.2)"));
    EXPECT_FALSE(console().runInBackground("pass"));
    EXPECT_FALSE(console().run("pass").ok);
    EXPECT_TRUE(queue_.pumpUntil([&] { return queue_.finished; }));
}

TEST_F(BackgroundScript, CancelStopsIt) {
    ASSERT_TRUE(start("while True:\n    pass"));
    console().cancel();
    EXPECT_TRUE(queue_.pumpUntil([&] { return queue_.finished; }));
    EXPECT_TRUE(queue_.result.cancelled);
}

TEST_F(BackgroundScript, AbortStopsTheScriptAndSkipsTheResult) {
    Probe& calls = probe();
    calls.calls = 0;
    ASSERT_TRUE(start("while True:\n    codetools._probe.on_main()"));
    queue_.pumpUntil([&] { return calls.calls >= 2; });
    EXPECT_TRUE(console().abort());   // the script waits for a call this thread no longer takes
    EXPECT_FALSE(console().running());
    queue_.pump();
    EXPECT_FALSE(queue_.finished) << "a completion posted before the abort is stale";
    EXPECT_TRUE(runToEnd("print('again')").ok);
}

TEST_F(BackgroundScript, AnAbortDoesNotWaitForACallThatDoesNotReturn) {
    ASSERT_TRUE(start("import time\nprint('in')\ntime.sleep(1.5)"));
    queue_.pumpUntil([&] { return !console().outputSoFar().empty(); });
    EXPECT_FALSE(console().abort(std::chrono::milliseconds(100)));
    EXPECT_TRUE(console().running());
    EXPECT_TRUE(console().abort(std::chrono::seconds(10))) << "it returned after all";
    EXPECT_TRUE(runToEnd("print('again')").ok);
}

namespace {

// Ends its process from a console whose script would not stop, or whose script's own thread still runs: neither may hang.
[[noreturn]] void endWith(const char* code) {
    {
        MainQueue queue;
        ScriptConsole ending{fs::path(PYTHON_HOME_DIR)};
        ending.setHost(&queue);
        ending.runInBackground(code);
        queue.pumpUntil([&] { return !ending.outputSoFar().empty() || queue.finished; });
    }
    std::exit(7);
}

}  // namespace

TEST(ScriptConsoleDeathTest, TheProcessEndsWithAScriptStuckInACall) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EXIT(endWith("import time\nprint('in')\ntime.sleep(60)"), ::testing::ExitedWithCode(7), "");
    EXPECT_EXIT(endWith("import threading, time\nthreading.Thread(target=time.sleep, args=(60,)).start()\nprint('in')"),
                ::testing::ExitedWithCode(7), "");
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(30));
}
