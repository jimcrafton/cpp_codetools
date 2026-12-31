// dbg::DapSession against the real debuggers in WSL, through the agent: lldb-dap 20 and 23 (fixtures/dap/get_lldb.sh) and the installed gdb. Each one
// that isn't there is skipped. With CODETOOLS_DAP_RECORD=<folder> the scenarios are recorded, for test_dap_session.cpp: unittests/fixtures/dap/README.md.
#include "dapscenarios.h"
#include "remotehost.h"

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

class RemoteDebug : public testing::TestWithParam<std::string> {
protected:
    // One host and one compiled program for all of them.
    static void SetUpTestSuite() {
        if (!hasProgram()) {
            return;
        }
        home_ = new Home();
        host_ = new Connected(wslHost(), home_->folder());
        std::ifstream in(DAP_FIXTURES "/target.cpp", std::ios::binary);
        const std::string source = wsl("wslpath -u '" + std::filesystem::path(DAP_FIXTURES).generic_string() + "'");
        // The same folder each time, for the recordings.
        wsl("mkdir -p " + std::string(kFolder) + " && cd " + kFolder + " && cp '" + source + "/target.cpp' . && c++ -g -O0 -pthread -o target target.cpp && cp target 'a copy'");
        built_ = wsl("test -x " + std::string(kFolder) + "/target && echo yes") == "yes";
    }
    static void TearDownTestSuite() {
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
        program_.folder = kFolder;
        program_.gdb = GetParam() == "gdb";
        if (program_.gdb) {
            arguments_ = {"gdb", "-q", "-i", "dap"};
            if (wsl("command -v gdb").empty()) {
                GTEST_SKIP() << "no gdb in WSL";
            }
            return;
        }
        const std::string version = GetParam().substr(5);
        const std::string folder = wsl("printf %s ~/.cache/codetools-tests/lldb/" + version + "/usr/lib");
        if (wsl("test -x " + folder + "/llvm-" + version + "/bin/lldb-dap && echo yes") != "yes") {
            GTEST_SKIP() << "no lldb-dap " << version << ": unittests/fixtures/dap/get_lldb.sh";
        }
        arguments_ = {folder + "/llvm-" + version + "/bin/lldb-dap"};
        environment_ = {{"LD_LIBRARY_PATH", folder + "/x86_64-linux-gnu:" + folder + "/llvm-" + version + "/lib"},
            {"PYTHONPATH", folder + "/python3/dist-packages:" + folder + "/llvm-" + version + "/lib/python3/dist-packages"}};
    }
    DapSession::Options options(const std::string& recordAs = {}) {
        DapSession::Options out;
        out.adapter = program_.gdb ? DapSession::Adapter::Gdb : DapSession::Adapter::Lldb;
        std::shared_ptr<std::ofstream> file;
        const char* folder = std::getenv("CODETOOLS_DAP_RECORD");
        if (folder != nullptr && !recordAs.empty()) {
            file = std::make_shared<std::ofstream>(std::filesystem::path(folder) / (GetParam() + "-" + recordAs + ".txt"), std::ios::binary);
        }
        out.connect = [this, file]() -> std::unique_ptr<DapPipe> {
            HostProcessOptions process;
            process.args = arguments_;
            process.cwd = kFolder;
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

    static constexpr const char* kFolder = "/tmp/codetools-dap";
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

INSTANTIATE_TEST_SUITE_P(Debuggers, RemoteDebug, testing::Values("lldb-23", "lldb-20", "gdb"), nameOf);

TEST_P(RemoteDebug, Scenarios) {
    for (const auto& [name, scenario] : all()) {
        SCOPED_TRACE(name);
        DapSession session(options(name));
        scenario(session, program_);
        if (HasFatalFailure()) {
            ADD_FAILURE() << session.console();
            return;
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
    const std::string make = std::string("cd ") + kFolder + " && printf '%s\\n' '#include <sys/prctl.h>' '#include <unistd.h>' " +
        "'int main(void) { prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0); for (int i = 0; i < 6000; ++i) { usleep(10000); } }' > open.c && cc -g -o open open.c && echo yes";
    ASSERT_EQ(wsl(make), "yes");
    // Each lives as long as its wsl.exe.
    struct Other {
        std::uint32_t pid = 0;
        build::Process process;
    };
    const auto start = [](Other& other, const std::string& program) {
        build::ProcessOptions run;
        run.args = {"wsl.exe", "--exec", "sh", "-c", "echo $$; exec " + std::string(kFolder) + "/" + program};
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

    if (wsl("cat /proc/sys/kernel/yama/ptrace_scope") == "1") {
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
    wsl(program_.gdb ? "pkill -9 -f 'gdb -q -i [d]ap'" : "pkill -9 -f '/codetools-tests/.*/[l]ldb-dap'");
    for (int i = 0; i < 100 && session.snapshot().state == SessionState::Paused; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    s = session.snapshot();
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_EQ(s.error.rfind("the debugger ended", 0), 0u) << s.error;
}

// The pipe to a debugger on this computer: wsl.exe is one, as far as it knows.
TEST_P(RemoteDebug, OnALocalPipe) {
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
