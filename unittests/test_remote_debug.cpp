// dbg::DapSession against the real debuggers in WSL, through the agent: lldb-dap 20 and 23 (fixtures/dap/get_lldb.sh) and the installed gdb. Each one
// that isn't there is skipped. With CODETOOLS_DAP_RECORD=<folder> the scenarios are recorded, for test_dap_session.cpp: unittests/fixtures/dap/README.md.
#include "dapscenarios.h"
#include "remotehost.h"
#include "remotescreen.h"

#include <dbg/dapreader.h>
#include <remote/debugpipe.h>

#include <cstdlib>
#include <future>
#include <mutex>

using namespace remote;
using namespace remotehost;
using namespace dapscenarios;

namespace {

// What goes through a pipe, line by line: "> request" and "< message".
class RecordingPipe : public DapPipe {
public:
    RecordingPipe(std::unique_ptr<DapPipe> pipe, std::shared_ptr<std::ofstream> file) : pipe_(std::move(pipe)), file_(std::move(file)) {}
    ~RecordingPipe() override { close(); }
    bool start(Events events, std::string& error) override {
        *file_ << "=\n";
        Events mine = events;
        mine.data = [this, data = events.data](const char* bytes, std::size_t size) {
            std::string problem;
            reader_.feed(bytes, size, [this](dbg::DapReader::Message message) { line("< " + mcp::toJsonText(*message)); }, problem);
            data(bytes, size);
        };
        return pipe_->start(std::move(mine), error);
    }
    bool write(const std::string& data) override {
        line("> " + data.substr(data.find("\r\n\r\n") + 4));
        return pipe_->write(data);
    }
    void close() override { pipe_->close(); }

private:
    void line(const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        *file_ << text << "\n";
    }

    std::unique_ptr<DapPipe> pipe_;
    std::shared_ptr<std::ofstream> file_;
    std::mutex mutex_;
    dbg::DapReader reader_;
};

constexpr const char* kHostsOwn = "lldb-own";

std::vector<std::string> debuggers() {
    return otherHost() ? std::vector<std::string>{kHostsOwn} : std::vector<std::string>{"lldb-23", "lldb-20", "gdb"};
}

class RemoteDebug : public testing::TestWithParam<std::string> {
protected:
    // One host and one compiled program for all of them.
    static void SetUpTestSuite() {
        if (!hasProgram()) {
            return;
        }
        home_ = new Home();
        host_ = new Connected(wslHost(), home_->folder());
        // The same folder each time, for the recordings.
        wsl("mkdir -p " + folder());
        copyThere(DAP_FIXTURES "/target.cpp", folder() + "/target.cpp");
        wsl("cd " + folder() + " && c++ -g -O0 -pthread -o target target.cpp && cp target 'a copy'");
        built_ = wsl("test -x " + folder() + "/target && echo yes") == "yes";
        if (!onMac()) {
            copyThere(DAP_FIXTURES "/make_cores.sh", folder() + "/make_cores.sh");
            copyThere(DAP_FIXTURES "/many.cpp", folder() + "/many.cpp");
            wsl("cd " + folder() + " && sh ./make_cores.sh");
        }
    }
    static void TearDownTestSuite() {
        if (otherHost()) {
            wsl("rm -rf " + folder());
        }
        delete host_;
        delete home_;
        host_ = nullptr;
        home_ = nullptr;
    }
    void SetUp() override {
        NEEDS_AGENT();
        ASSERT_TRUE(host_->started()) << host_->problem;
        if (!built_) {
            GTEST_SKIP() << "no C++ compiler in WSL";
        }
        program_.folder = folder();
        program_.mac = onMac();
        program_.gdb = GetParam() == "gdb";
        if (program_.gdb) {
            arguments_ = {"gdb", "-q", "-i", "dap"};
            if (wsl("command -v gdb").empty()) {
                GTEST_SKIP() << "no gdb in WSL";
            }
            return;
        }
        if (GetParam() == kHostsOwn) {
            arguments_ = {wsl("xcrun --find lldb-dap 2>/dev/null || command -v lldb-dap")};
            if (arguments_[0].empty()) {
                GTEST_SKIP() << "no lldb-dap there";
            }
            return;
        }
        const std::string version = GetParam().substr(5);
        const std::string unpacked = wsl("printf %s ~/.cache/codetools-tests/lldb/" + version + "/usr/lib");
        if (wsl("test -x " + unpacked + "/llvm-" + version + "/bin/lldb-dap && echo yes") != "yes") {
            GTEST_SKIP() << "no lldb-dap " << version << ": unittests/fixtures/dap/get_lldb.sh";
        }
        arguments_ = {unpacked + "/llvm-" + version + "/bin/lldb-dap"};
        environment_ = {{"LD_LIBRARY_PATH", unpacked + "/x86_64-linux-gnu:" + unpacked + "/llvm-" + version + "/lib"},
            {"PYTHONPATH", unpacked + "/python3/dist-packages:" + unpacked + "/llvm-" + version + "/lib/python3/dist-packages"}};
    }
    DapSession::Options options(const std::string& recordAs = {}) {
        DapSession::Options out;
        out.adapter = program_.gdb ? DapSession::Adapter::Gdb : DapSession::Adapter::Lldb;
        std::shared_ptr<std::ofstream> file;
        const char* records = std::getenv("CODETOOLS_DAP_RECORD");
        if (records != nullptr && !recordAs.empty()) {
            file = std::make_shared<std::ofstream>(std::filesystem::path(records) / (GetParam() + "-" + recordAs + ".txt"), std::ios::binary);
        }
        out.connect = [this, file]() -> std::unique_ptr<DapPipe> {
            HostProcessOptions process;
            process.args = arguments_;
            process.cwd = folder();
            process.env = environment_;
            auto pipe = std::make_unique<AgentPipe>(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent), process);
            if (file) {
                return std::make_unique<RecordingPipe>(std::move(pipe), file);
            }
            return pipe;
        };
        return out;
    }
    static std::string running(const std::string& what) { return wsl("pgrep -f '" + what + "' | grep -v $$"); }

    static const std::string& folder() {
        static const std::string path = onMac() ? "/private/tmp/codetools-dap" : "/tmp/codetools-dap";
        return path;
    }
    static inline Home* home_ = nullptr;
    static inline Connected* host_ = nullptr;
    static inline bool built_ = false;
    Program program_;
    std::vector<std::string> arguments_;
    std::vector<std::pair<std::string, std::string>> environment_;
};

std::string nameOf(const testing::TestParamInfo<std::string>& info) {
    std::string name = info.param;
    name.erase(std::remove(name.begin(), name.end(), '-'), name.end());
    return name;
}

} // namespace

INSTANTIATE_TEST_SUITE_P(Debuggers, RemoteDebug, testing::ValuesIn(debuggers()), nameOf);

TEST_P(RemoteDebug, Scenarios) {
    for (const auto& [name, scenario] : all()) {
        if (onMac() && name.find("Core") != std::string::npos) {
            continue;   // no core dumps there
        }
        SCOPED_TRACE(name);
        DapSession session(options(name));
        scenario(session, program_);
        if (HasFatalFailure()) {
            ADD_FAILURE() << session.console();
            return;
        }
    }
}

TEST_P(RemoteDebug, ACoresCrashedThreadIsShownFirst) {
    NOT_ON_A_MAC("no core dumps");
    DapSession session(options());
    LaunchOptions launch;
    launch.core = folder() + "/many core";
    ASSERT_TRUE(session.launch(launch).ok);
    const Snapshot s = session.waitForStop();
    ASSERT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stops, 1u);
    EXPECT_EQ(s.stack.at(0).function.rfind("crash", 0), 0u) << s.stack.at(0).function;
    std::vector<ThreadInfo> threads;
    ASSERT_TRUE(session.threads(threads).ok);
    ASSERT_EQ(threads.size(), 3u);
    for (const ThreadInfo& thread : threads) {
        if (!thread.current) {
            ASSERT_TRUE(session.selectThread(thread.engineId).ok);
            EXPECT_NE(session.snapshot().stack.at(0).function.rfind("crash", 0), 0u);
        }
    }
}

TEST_P(RemoteDebug, ItBreaksIntoARunningProgramAndChangesIt) {
    DapSession session(options());
    EXPECT_FALSE(session.breakNow().ok);
    begin(session, program_, "spin");
    ASSERT_TRUE(session.resume().ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ASSERT_EQ(session.snapshot().state, SessionState::Running);
    ASSERT_TRUE(session.breakNow().ok);
    Snapshot s = session.waitForStop(std::chrono::seconds(10));
    EXPECT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stop.kind, StopKind::Break) << say(s);
    // A breakpoint while it runs, without a stop that is seen.
    const std::uint64_t stops = s.stops;
    ASSERT_TRUE(session.resume().ok);
    std::uint32_t none = 0;
    ASSERT_TRUE(session.addBreakpoint(program_.source(), lineOf("CALL"), &none).ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    s = session.snapshot();
    EXPECT_EQ(s.state, SessionState::Running) << say(s);
    EXPECT_EQ(s.stops, stops);
    EXPECT_FALSE(s.breakpoints.at(0).pending);
    std::uint32_t id = 0;
    ASSERT_TRUE(session.addBreakpoint(program_.source(), lineOf("SPIN"), &id).ok);
    s = session.waitForStop(std::chrono::seconds(10));
    EXPECT_EQ(s.stop.kind, StopKind::Breakpoint) << say(s);
    EXPECT_EQ(s.stop.breakpointId, id);
    // Ended while it runs: nothing is left there.
    ASSERT_TRUE(session.removeBreakpoint(id).ok);
    ASSERT_TRUE(session.resume().ok);
    session.terminate();
    EXPECT_EQ(session.snapshot().state, SessionState::Exited);
    EXPECT_EQ(running("codetools-dap/target [s]pin"), "");
}

TEST_P(RemoteDebug, ItAttachesAndLetsGo) {
    // One that any program may debug: Ubuntu allows only a parent.
    const std::string make = std::string("cd ") + folder() + " && printf '%s\\n' " + (onMac() ? "" : "'#include <sys/prctl.h>' ") + "'#include <unistd.h>' " +
        "'int main(void) { " + (onMac() ? "" : "prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0); ") + "for (int i = 0; i < 6000; ++i) { usleep(10000); } }' > open.c && cc -g -o open open.c && echo yes";
    ASSERT_EQ(wsl(make), "yes");
    // Each lives as long as its wsl.exe or ssh.exe.
    struct Other {
        std::uint32_t pid = 0;
        build::Process process;
    };
    const auto start = [](Other& other, const std::string& program) {
        build::ProcessOptions run;
        run.args = wslHost().run("echo $$; exec " + folder() + "/" + program, false);
        run.env = build::currentEnvironment();
        std::promise<std::uint32_t> said;
        std::string error;
        ASSERT_TRUE(other.process.start(run, [&said](const std::string& line) { said.set_value(static_cast<std::uint32_t>(std::stoul(line))); }, [](int) {}, error)) << error;
        other.pid = said.get_future().get();
    };
    Other open;
    start(open, "open");
    const std::uint32_t pid = open.pid;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    DapSession session(options());
    ASSERT_TRUE(session.attach(pid).ok);
    Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Paused) << say(s) << session.console();
    EXPECT_EQ(s.stop.kind, StopKind::InitialBreak);
    EXPECT_EQ(s.processId.value_or(0), pid);
    const Result detached = session.detach();
    EXPECT_TRUE(detached.ok) << detached.error;
    EXPECT_EQ(session.snapshot().state, SessionState::Exited);
    EXPECT_EQ(wsl("kill -0 " + std::to_string(pid) + " && echo lives"), "lives");
    wsl("kill " + std::to_string(pid));

    if (!onMac() && wsl("cat /proc/sys/kernel/yama/ptrace_scope") == "1") {
        Other closed;
        start(closed, "target spin");
        ASSERT_TRUE(session.attach(closed.pid).ok);
        s = session.waitForStop();
        EXPECT_EQ(s.state, SessionState::Exited) << say(s);
        EXPECT_NE(s.error.find("ptrace_scope"), std::string::npos) << s.error;
        wsl("kill " + std::to_string(closed.pid));
    }
}

TEST_P(RemoteDebug, ALaunchedProgramIsNotLetGo) {
    DapSession session(options());
    begin(session, program_, "");
    EXPECT_FALSE(session.detach().ok);
    EXPECT_EQ(session.snapshot().state, SessionState::Paused);
}

TEST_P(RemoteDebug, ADebuggerThatIsMissingOrDiesSaysSo) {
    const std::vector<std::string> real = std::exchange(arguments_, {"/nosuch/debugger"});
    DapSession session(options());
    ASSERT_TRUE(session.launch(dapscenarios::options(program_, "")).ok);
    Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_FALSE(s.error.empty());
    arguments_ = real;
    begin(session, program_, "");
    wsl(GetParam() == kHostsOwn ? "for p in $(pgrep -f '" + home_->folder() + "/.codetools/[a]gent'); do pkill -9 -P $p; done"   // only what our agent runs
        : program_.gdb ? "pkill -9 -f 'gdb -q -i [d]ap'" : "pkill -9 -f '/codetools-tests/.*/[l]ldb-dap'");
    for (int i = 0; i < 100 && session.snapshot().state == SessionState::Paused; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    s = session.snapshot();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_EQ(s.error.rfind("the debugger ended", 0), 0u) << s.error;
}

// A program in a terminal: compiled once, and lldb-dap's helper there needs the same variables as lldb-dap.
class RemoteDebugTerminal : public RemoteDebug {
protected:
    void SetUp() override {
        NOT_ON_A_MAC("Xcode's lldb-dap can't debug in a terminal (debugsInTerminal)");
        RemoteDebug::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        copyThere(DAP_FIXTURES "/asks.cpp", folder() + "/asks.cpp");
        ASSERT_EQ(wsl("cd " + folder() + " && { test asks -nt asks.cpp || c++ -g -O0 -o asks asks.cpp; } && echo yes"), "yes");
        launch_.exe = folder() + "/asks";
        launch_.cwd = folder();
        for (const auto& [name, value] : environment_) {
            launch_.environment.push_back(name + "=" + value);
        }
        launch_.environment.push_back("PATH=/usr/bin:/bin");
        launch_.environment.push_back("TERM=xterm-256color");
        std::ifstream in(DAP_FIXTURES "/asks.cpp");
        std::string line;
        for (std::uint32_t number = 1; std::getline(in, line); ++number) {
            hello_ = line.find("MARK_HELLO") != std::string::npos ? number : hello_;
        }
    }
    DapSession::Options with(const Screen& screen) {
        DapSession::Options out = options();
        out.terminal = screen.terminal;
        return out;
    }
    // Launched, and past the program's start.
    void start(DapSession& session, Screen& screen) {
        const Result launched = session.launch(launch_);
        ASSERT_TRUE(launched.ok) << launched.error;
        const Snapshot s = session.waitForStop();
        ASSERT_EQ(s.state, SessionState::Paused) << say(s) << session.console() << screen.text;
        EXPECT_EQ(s.stop.kind, StopKind::InitialBreak) << say(s);
        EXPECT_TRUE(s.processId.has_value());
        ASSERT_TRUE(session.resume().ok);
        ASSERT_TRUE(screen.has("Your name? ")) << say(session.snapshot()) << session.console() << screen.text;
    }
    static Snapshot stop(DapSession& session) {
        for (int i = 0; i < 400 && session.snapshot().state == SessionState::Running; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return session.snapshot();
    }
    LaunchOptions launch_;
    std::uint32_t hello_ = 0;
};

INSTANTIATE_TEST_SUITE_P(Debuggers, RemoteDebugTerminal, testing::ValuesIn(debuggers()), nameOf);

TEST_P(RemoteDebugTerminal, TheProgramIsTypedTo) {
    Screen screen(host_->agent);
    DapSession session(with(screen));
    ASSERT_TRUE(session.addBreakpoint(launch_.cwd / "asks.cpp", hello_).ok);
    ASSERT_NO_FATAL_FAILURE(start(session, screen));
    EXPECT_TRUE(screen.has("terminals 111, 100 x 25, xterm-256color")) << screen.text;
    screen.terminal->type("Zo\xC3\xAB\r");
    Snapshot s = stop(session);
    ASSERT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stop.kind, StopKind::Breakpoint);
    EXPECT_EQ(s.current.line, hello_);
    std::vector<Variable> locals;
    EXPECT_TRUE(session.locals(locals).ok);
    ASSERT_TRUE(session.resume().ok);
    s = stop(session);
    EXPECT_EQ(s.state, SessionState::Exited) << say(s);
    EXPECT_EQ(s.exitCode.value_or(0), 5u);
    EXPECT_EQ(s.error, "");
    EXPECT_EQ(screen.end().value_or(-1), 5);
    EXPECT_TRUE(screen.has("Hello, Zo\xC3\xAB.")) << screen.text;
    EXPECT_EQ(session.console().find("Hello, "), std::string::npos) << session.console();
}

TEST_P(RemoteDebugTerminal, CtrlCStopsItInTheDebugger) {
    Screen screen(host_->agent);
    DapSession session(with(screen));
    ASSERT_NO_FATAL_FAILURE(start(session, screen));
    screen.terminal->type("\x03");
    Snapshot s = stop(session);
    ASSERT_EQ(s.state, SessionState::Paused) << say(s) << screen.text;
    EXPECT_NE(s.stop.text.find("SIGINT"), std::string::npos) << say(s);
    ASSERT_TRUE(session.resume().ok);
    screen.terminal->type("again\r");
    EXPECT_TRUE(screen.has("Hello, again.")) << screen.text;
    EXPECT_EQ(stop(session).state, SessionState::Exited);
}

TEST_P(RemoteDebugTerminal, StoppingTheDebuggerOrClosingTheTerminalLeavesNothing) {
    {
        Screen screen(host_->agent);
        DapSession session(with(screen));
        ASSERT_NO_FATAL_FAILURE(start(session, screen));
        session.terminate();
        EXPECT_TRUE(screen.end().has_value());
        EXPECT_FALSE(screen.terminal->running());
        EXPECT_EQ(running("^" + folder() + "/[a]sks"), "");
    }
    Screen screen(host_->agent);
    DapSession session(with(screen));
    ASSERT_NO_FATAL_FAILURE(start(session, screen));
    screen.terminal->close();
    EXPECT_EQ(screen.end().value_or(0), build::Process::kKilledExitCode);
    const Snapshot s = stop(session);
    EXPECT_EQ(s.state, SessionState::Exited) << say(s);
    EXPECT_EQ(running("^" + folder() + "/[a]sks"), "");
}

TEST_P(RemoteDebugTerminal, WithoutATerminalToBeHadTheLaunchFails) {
    Screen screen(host_->agent);
    screen.terminal->close();
    DapSession session(with(screen));
    ASSERT_TRUE(session.launch(launch_).ok);
    const Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_NE(s.error, "");
}

TEST_P(RemoteDebugTerminal, AProgramThatCanNotStartEndsTheTerminalToo) {
    Screen screen(host_->agent);
    DapSession session(with(screen));
    launch_.exe = folder() + "/nosuch";
    ASSERT_TRUE(session.launch(launch_).ok);
    const Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_NE(s.error, "");
    EXPECT_TRUE(screen.end().has_value());
}

// The pipe to a debugger on this computer: wsl.exe is one, as far as it knows.
TEST_P(RemoteDebug, OnALocalPipe) {
    NOT_ON_A_MAC("the pipe here is wsl.exe");
    DapSession::Options local = options();
    local.connect = [this]() -> std::unique_ptr<DapPipe> {
        build::ProcessOptions process;
        process.args = {"wsl.exe", "--exec", "env"};
        for (const auto& [name, value] : environment_) {
            process.args.push_back(name + "=" + value);
        }
        process.args.insert(process.args.end(), arguments_.begin(), arguments_.end());
        return std::make_unique<LocalPipe>(process);
    };
    DapSession session(local);
    steps(session, program_);
}
