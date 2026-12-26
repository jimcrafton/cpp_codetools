// The terminal's session (ide/terminal/PtySession.h) against a real PowerShell, and the environment it gets (Shell.h).
#include <terminal/PtySession.h>
#include <terminal/Shell.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <tlhelp32.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

constexpr std::chrono::seconds kWait{30};

// A shell without the user's profile, everything it wrote, and a folder for what it reports in files.
class Terminal {
public:
    Terminal() {
        folder_ = fs::temp_directory_path() / ("pty_session_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
        fs::create_directories(folder_);
    }
    ~Terminal() {
        session.close();
        std::error_code ec;
        fs::remove_all(folder_, ec);
    }

    bool start(std::vector<std::string> args = {}) {
        PtyOptions options;
        if (args.empty()) {
            args = shellCommand(build::currentEnvironment());
            args.push_back("-NoProfile");
        }
        options.args = args;
        options.cwd = folder_;
        std::string error;
        const bool started = session.start(options, [this](std::string_view bytes, bool) {
            std::lock_guard<std::mutex> lock(mutex_);
            text_ += bytes;
            changed_.notify_all();
        }, [this](int code) {
            std::lock_guard<std::mutex> lock(mutex_);
            exits_.push_back(code);
            changed_.notify_all();
        }, error);
        EXPECT_TRUE(started) << error;
        return started;
    }

    // Whether `needle` has been written (from byte `from` on), or is within the wait.
    bool shows(const std::string& needle, std::size_t from = 0) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, kWait, [&]() { return text_.find(needle, from) != std::string::npos; });
    }
    bool exited() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, kWait, [&]() { return !exits_.empty(); });
    }
    std::string text() {
        std::lock_guard<std::mutex> lock(mutex_);
        return text_;
    }
    std::vector<int> exits() {
        std::lock_guard<std::mutex> lock(mutex_);
        return exits_;
    }

    // Runs `ping -t` in a console of its own, as a program that outlives its command would, and opens it.
    HANDLE startGrandchild(const std::string& after = "") {
        session.write("(Start-Process ping -ArgumentList '-t','127.0.0.1' -WindowStyle Hidden -PassThru).Id | Set-Content -Encoding ascii pid.tmp; "
                      "Rename-Item pid.tmp pid.txt; while (!(Test-Path go)) { Start-Sleep -Milliseconds 50 }; " + after + "\r");
        const auto end = std::chrono::steady_clock::now() + kWait;
        while (!fs::exists(folder_ / "pid.txt") && std::chrono::steady_clock::now() < end) {
            ::Sleep(50);
        }
        DWORD pid = 0;
        std::ifstream(folder_ / "pid.txt") >> pid;
        HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
        std::ofstream(folder_ / "go") << "x";
        return process;
    }

    PtySession session;

private:
    fs::path folder_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::string text_;
    std::vector<int> exits_;
};

// The processes this one started that still run: the pseudoconsole hosts are among them, and are in no job.
std::size_t childProcesses() {
    std::size_t count = 0;
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more; more = ::Process32NextW(snapshot, &entry)) {
        if (entry.th32ParentProcessID == ::GetCurrentProcessId()) {
            ++count;
        }
    }
    ::CloseHandle(snapshot);
    return count;
}

} // namespace

TEST(PtySession, GtestWritesItsColoursAsItDoesInATerminal) {
    Terminal terminal;
    ASSERT_TRUE(terminal.start({COLOUR_TEST_EXE}));
    ASSERT_TRUE(terminal.exited());
    const std::string text = terminal.text();
    // Bright green (gtest sets console attributes; the console host turns them into SGR), then back to the default.
    const std::size_t passed = text.find("[  PASSED  ] \x1b[m");
    ASSERT_NE(passed, std::string::npos) << text;
    const bool green = text.rfind("\x1b[38;5;10m", passed) != std::string::npos || text.rfind("\x1b[92m", passed) != std::string::npos;
    EXPECT_TRUE(green) << text;
    EXPECT_EQ(terminal.exits(), std::vector<int>{0});
}

TEST(PtySession, CtrlCStopsTheCommandAndLeavesTheShell) {
    Terminal terminal;
    ASSERT_TRUE(terminal.start());
    ASSERT_TRUE(terminal.shows("PS "));
    terminal.session.write("ping -t 127.0.0.1\r");
    ASSERT_TRUE(terminal.shows("TTL")) << terminal.text();
    const std::size_t before = terminal.text().size();
    EXPECT_TRUE(terminal.session.interrupt());
    // The prompt is back only once ping has ended. Waited for: Ctrl+C throws away what was typed and not read yet.
    ASSERT_TRUE(terminal.shows("PS ", before)) << terminal.text();
    // Put together by the shell: the typed command is echoed too.
    terminal.session.write("'still' + 'here'\r");
    EXPECT_TRUE(terminal.shows("stillhere")) << terminal.text();
    EXPECT_TRUE(terminal.exits().empty());
}

TEST(PtySession, CtrlCWorksWhenWeWereStartedWithItIgnored) {
    ASSERT_TRUE(::SetConsoleCtrlHandler(nullptr, TRUE));   // as Git Bash starts a program
    Terminal terminal;
    const bool started = terminal.start();
    ::SetConsoleCtrlHandler(nullptr, FALSE);
    ASSERT_TRUE(started);
    ASSERT_TRUE(terminal.shows("PS "));
    terminal.session.write("ping -t 127.0.0.1\r");
    ASSERT_TRUE(terminal.shows("TTL")) << terminal.text();
    const std::size_t before = terminal.text().size();
    EXPECT_TRUE(terminal.session.interrupt());
    EXPECT_TRUE(terminal.shows("PS ", before)) << terminal.text();
}

TEST(PtySession, TheProgramSeesTheSizeAndAResize) {
    Terminal terminal;
    ASSERT_TRUE(terminal.start());
    ASSERT_TRUE(terminal.shows("PS "));
    const std::string ask = "'size=' + [Console]::WindowWidth + 'x' + [Console]::WindowHeight\r";
    terminal.session.write(ask);
    EXPECT_TRUE(terminal.shows("size=120x30")) << terminal.text();
    std::string error;
    ASSERT_TRUE(terminal.session.resize({91, 23}, error)) << error;
    terminal.session.write(ask);
    EXPECT_TRUE(terminal.shows("size=91x23")) << terminal.text();
    EXPECT_FALSE(terminal.session.resize({0, 23}, error));
    EXPECT_FALSE(terminal.session.resize({91, 40000}, error));
}

TEST(PtySession, CloseEndsWhatTheShellStarted) {
    const std::size_t before = childProcesses();
    Terminal terminal;
    ASSERT_TRUE(terminal.start());
    ASSERT_TRUE(terminal.shows("PS "));
    HANDLE grandchild = terminal.startGrandchild();
    ASSERT_NE(grandchild, nullptr) << terminal.text();
    EXPECT_EQ(::WaitForSingleObject(grandchild, 0), static_cast<DWORD>(WAIT_TIMEOUT));
    terminal.session.close();
    EXPECT_EQ(::WaitForSingleObject(grandchild, 5000), static_cast<DWORD>(WAIT_OBJECT_0));
    ::CloseHandle(grandchild);
    EXPECT_FALSE(terminal.session.running());
    EXPECT_EQ(terminal.exits(), std::vector<int>{build::Process::kKilledExitCode});
    EXPECT_FALSE(terminal.session.write("x"));
    std::string error;
    EXPECT_FALSE(terminal.session.resize({80, 25}, error));
    for (int i = 0; i < 100 && childProcesses() > before; ++i) {
        ::Sleep(50);
    }
    EXPECT_EQ(childProcesses(), before) << "the console host is still there";
}

TEST(PtySession, TheShellsOwnExitEndsWhatItLeftBehindToo) {
    Terminal terminal;
    ASSERT_TRUE(terminal.start());
    ASSERT_TRUE(terminal.shows("PS "));
    HANDLE grandchild = terminal.startGrandchild("exit 7");
    ASSERT_NE(grandchild, nullptr) << terminal.text();
    EXPECT_TRUE(terminal.exited());
    EXPECT_EQ(terminal.exits(), std::vector<int>{7});
    EXPECT_EQ(::WaitForSingleObject(grandchild, 5000), static_cast<DWORD>(WAIT_OBJECT_0));
    ::CloseHandle(grandchild);
    ASSERT_TRUE(terminal.start()) << "and it can be started again";
}

TEST(PtySession, CloseDuringHeavyOutputDoesNotHang) {
    Terminal terminal;
    ASSERT_TRUE(terminal.start());
    ASSERT_TRUE(terminal.shows("PS "));
    terminal.session.write("for (;;) { 'y' * 100 }\r");
    ASSERT_TRUE(terminal.shows(std::string(100, 'y'))) << terminal.text();
    const auto started = std::chrono::steady_clock::now();
    terminal.session.close();
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
}

TEST(PtySession, SaysWhyItCannotStart) {
    PtySession session;
    PtyOptions options;
    std::string error;
    EXPECT_FALSE(session.start(options, {}, {}, error));
    EXPECT_FALSE(error.empty());
    options.args = {"no_such_program_here.exe"};
    error.clear();
    EXPECT_FALSE(session.start(options, {}, {}, error));
    EXPECT_NE(error.find("no_such_program_here.exe"), std::string::npos) << error;
    EXPECT_FALSE(session.running());
}

TEST(TerminalShell, TheEnvironmentHasNoClaudeCredentials) {
    const build::Environment env = shellEnvironment({{"PATH", "x"}, {"anthropic_api_key", "k"}, {"AWS_PROFILE", "p"}, {"ANTHROPIC_API_KEYS", "kept"}});
    EXPECT_EQ(env, (build::Environment{{"PATH", "x"}, {"ANTHROPIC_API_KEYS", "kept"}}));
}
