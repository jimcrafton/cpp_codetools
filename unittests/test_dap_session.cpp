// dbg::DapReader, and dbg::DapSession against recorded debuggers (fixtures/dap/recorded) and scripted ones that misbehave.
#include "dapscenarios.h"

#include <dbg/dapreader.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>

using namespace dapscenarios;

namespace {

std::vector<std::string> read(DapReader& reader, const std::string& bytes, std::string& problem, std::size_t piece = 1) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < bytes.size() && problem.empty(); at += piece) {
        const std::string part = bytes.substr(at, piece);
        reader.feed(part.data(), part.size(), [&](DapReader::Message message) { out.push_back(mcp::jget(message->doc(), "a").get_c_str("")); }, problem);
    }
    return out;
}

} // namespace

TEST(DapReader, ReadsMessagesInAnyPieces) {
    const std::string bytes = DapReader::framed("{\"a\":\"one\"}") + "content-length:  11\r\nX-Other: 1\r\n\r\n{\"a\":\"two\"}" + DapReader::framed("{\"a\":\"caf\\u00e9\"}");
    for (const std::size_t piece : {std::size_t(1), std::size_t(7), bytes.size()}) {
        DapReader reader;
        std::string problem;
        EXPECT_EQ(read(reader, bytes, problem, piece), (std::vector<std::string>{"one", "two", "caf\xc3\xa9"})) << piece;
        EXPECT_EQ(problem, "");
    }
}

TEST(DapReader, RefusesWhatIsNoMessage) {
    std::string deep = "{\"a\":";
    for (std::size_t i = 0; i < DapReader::kMaxDepth; ++i) {
        deep += "[";
    }
    for (const std::string& bytes : {std::string("Content-Length: 99999999999999999999\r\n\r\n"), "Content-Length: " + std::to_string(DapReader::kMaxMessage + 1) + "\r\n\r\n",
             std::string("Content-Length: -1\r\n\r\n"), std::string("Content-Length: \r\n\r\n"), std::string("Content-Length: 2x\r\n\r\n{}"), std::string("Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}"),
             std::string("hello\r\n\r\n"), std::string(DapReader::kMaxHeader + 10, 'x'), DapReader::framed("[]"), DapReader::framed("{\"a\":"), DapReader::framed(""), DapReader::framed(deep)}) {
        DapReader reader;
        std::string problem;
        EXPECT_TRUE(read(reader, bytes, problem, 64).empty());
        EXPECT_NE(problem, "") << bytes.substr(0, 60);
    }
}

TEST(DapSession, SplitsArgumentsAsAShellDoes) {
    std::vector<std::string> out;
    EXPECT_TRUE(DapSession::splitArguments("  a 'b c'  \"d \\\"e\\\" \\n\" f\\ g '' x'y'z ", out));
    EXPECT_EQ(out, (std::vector<std::string>{"a", "b c", "d \"e\" \\n", "f g", "", "xyz"}));
    EXPECT_FALSE(DapSession::splitArguments("a 'b", out));
}

namespace {

// Answers on a thread of its own, as a real one does.
class AnsweringPipe : public DapPipe {
public:
    // The messages that follow a request; nothing: the debugger ends.
    using Answer = std::function<std::optional<std::vector<std::string>>(const std::string& request)>;

    explicit AnsweringPipe(Answer answer) : answer_(std::move(answer)) {}
    ~AnsweringPipe() override { close(); }
    bool start(Events events, std::string&) override {
        events_ = std::move(events);
        worker_ = std::thread([this] { run(); });
        return true;
    }
    bool write(const std::string& data) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requests_.push_back(data.substr(data.find("\r\n\r\n") + 4));
        }
        changed_.notify_all();
        return true;
    }
    void close() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        changed_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

private:
    void run() {
        for (;;) {
            std::string request;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                changed_.wait(lock, [this] { return closed_ || !requests_.empty(); });
                if (closed_) {
                    return;
                }
                request = requests_.front();
                requests_.erase(requests_.begin());
            }
            const auto messages = answer_(request);
            if (!messages) {
                events_.ended("it had enough");
                return;
            }
            for (const std::string& message : *messages) {
                const std::string bytes = message[0] == '{' ? DapReader::framed(message) : message;
                events_.data(bytes.data(), bytes.size());
            }
        }
    }

    Answer answer_;
    Events events_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<std::string> requests_;
    bool closed_ = false;
    std::thread worker_;
};

// A recording is "=" for each start of the debugger, then "> request" and "< message" lines. The session must send exactly those requests.
class Recording {
public:
    explicit Recording(const std::string& name) {
        std::ifstream in(std::string(DAP_FIXTURES "/recorded/") + name + ".txt", std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line == "=") {
                starts_.push_back(lines_.size());
            }
            lines_.push_back(line);
        }
    }
    bool empty() const { return lines_.empty(); }
    std::unique_ptr<DapPipe> connect() {
        if (start_ == starts_.size()) {
            ADD_FAILURE() << "one start too many";
            return nullptr;
        }
        return std::make_unique<AnsweringPipe>([this, at = starts_[start_++] + 1](const std::string& request) mutable {
            std::vector<std::string> out;
            if (at >= lines_.size() || lines_[at] != "> " + request) {
                ADD_FAILURE() << "sent     " << request << "\nrecorded " << (at < lines_.size() ? lines_[at].substr(0, 500) : "nothing");
                return std::optional<std::vector<std::string>>();
            }
            for (++at; at < lines_.size() && lines_[at][0] == '<'; ++at) {
                out.push_back(lines_[at].substr(2));
            }
            return std::optional<std::vector<std::string>>(out);
        });
    }

private:
    std::vector<std::string> lines_;
    std::vector<std::size_t> starts_;
    std::size_t start_ = 0;
};

class RecordedDap : public testing::TestWithParam<std::string> {};

// Enough of a debugger to get to a first stop. more: its other answers, in place of an empty one.
AnsweringPipe::Answer scripted(std::function<std::vector<std::string>(const std::string& command, const std::string& answerTo)> more) {
    return [more = std::move(more)](const std::string& request) -> std::optional<std::vector<std::string>> {
        mcp::JsonReply json;
        EXPECT_FALSE(json5::from_string(request, json.doc()));
        const std::string command = mcp::jget(json.doc(), "command").get_c_str("");
        const std::string head = "{\"type\":\"response\",\"success\":true,\"request_seq\":" + std::to_string(static_cast<int>(mcp::jget(json.doc(), "seq").get<double>())) + ",\"command\":\"" + command + "\"";
        std::vector<std::string> out = more(command, head);
        if (!out.empty()) {
            return out;
        }
        out.push_back(head + ",\"body\":{}}");
        if (command == "launch") {
            out.push_back(R"({"type":"event","event":"initialized"})");
        } else if (command == "configurationDone") {
            out.push_back(R"({"type":"event","event":"stopped","body":{"reason":"entry","threadId":7}})");
        }
        return out;
    };
}

DapSession::Options optionsFor(const AnsweringPipe::Answer& answer) {
    DapSession::Options out;
    out.connect = [answer] { return std::make_unique<AnsweringPipe>(answer); };
    return out;
}

LaunchOptions anything() {
    LaunchOptions out;
    out.exe = "/tmp/x";
    return out;
}

} // namespace

INSTANTIATE_TEST_SUITE_P(Debuggers, RecordedDap, testing::Values("lldb-23", "lldb-20", "gdb"), [](const testing::TestParamInfo<std::string>& info) {
    std::string name = info.param;
    name.erase(std::remove(name.begin(), name.end(), '-'), name.end());
    return name;
});

TEST_P(RecordedDap, Scenarios) {
    for (const auto& [name, scenario] : all()) {
        SCOPED_TRACE(name);
        Recording recording(GetParam() + "-" + name);
        ASSERT_FALSE(recording.empty());
        DapSession::Options options;
        options.adapter = GetParam() == "gdb" ? DapSession::Adapter::Gdb : DapSession::Adapter::Lldb;
        options.connect = [&recording] { return recording.connect(); };
        Program program;
        program.folder = "/tmp/codetools-dap";
        program.gdb = GetParam() == "gdb";
        DapSession session(options);
        scenario(session, program);
        if (HasFailure()) {
            return;
        }
    }
}

TEST(DapSession, OpensNoFileTheDebuggerPutsOnAShare) {
    const auto stack = [](const std::string& command, const std::string& head) -> std::vector<std::string> {
        if (command != "stackTrace") {
            return {};
        }
        std::string frames;
        for (const char* path : {"//server/share/a.cpp", "\\\\\\\\server\\\\share\\\\a.cpp", "/x\\\\y", "\\\\\\\\.\\\\pipe\\\\x", "sysdeps/a.c", "/home/a.cpp", "/usr/b.c"}) {
            frames += (frames.empty() ? "" : ",") + std::string("{\"id\":1,\"name\":\"f\",\"line\":3,\"source\":{\"path\":\"") + path + "\"}}";
        }
        return {head + ",\"body\":{\"stackFrames\":[" + frames + "]}}"};
    };
    DapSession::Options options = optionsFor(scripted(stack));
    options.toLocal = [](const std::string& file) { return file == "/home/a.cpp" ? std::filesystem::path("D:/a.cpp") : std::filesystem::path(); };
    DapSession session(options);
    ASSERT_TRUE(session.launch(anything()).ok);
    const Snapshot s = session.waitForStop();
    ASSERT_EQ(s.stack.size(), 7u) << say(s);
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_TRUE(s.stack[i].where.file.empty()) << s.stack[i].where.file;
        EXPECT_TRUE(s.stack[i].external);
    }
    EXPECT_EQ(s.stack[5].where.file, "D:/a.cpp");
    EXPECT_EQ(s.stack[6].where.file, "/usr/b.c");
}

TEST(DapSession, ADebuggerThatSendsNonsenseIsEnded) {
    DapSession session(optionsFor(scripted([](const std::string& command, const std::string&) {
        return command == "stackTrace" ? std::vector<std::string>{"garbage\r\n\r\n"} : std::vector<std::string>();
    })));
    ASSERT_TRUE(session.launch(anything()).ok);
    Snapshot s = session.waitForStop();
    for (int i = 0; i < 100 && s.state != SessionState::Exited; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        s = session.snapshot();
    }
    EXPECT_EQ(s.state, SessionState::Exited);
    EXPECT_NE(s.error.find("isn't a message"), std::string::npos) << s.error;
}

TEST(DapSession, OddValuesAreNoCrash) {
    DapSession session(optionsFor(scripted([](const std::string& command, const std::string& head) -> std::vector<std::string> {
        if (command == "stackTrace") {
            return {R"({"type":"event","event":"module","body":7})", R"({"type":"event"})", R"({"type":"request","seq":4,"command":"runInTerminal"})", R"({"type":"response"})",
                head + R"(,"body":{"stackFrames":[1,null,"x",{"id":-1,"name":7,"line":1e300,"source":[]},{"id":"q","instructionPointerReference":"0xzz","moduleId":{}}]}})"};
        }
        if (command == "next") {
            return {head + "}", R"({"type":"event","event":"stopped","body":{"reason":7,"hitBreakpointIds":[1e300,-1,null,{}],"threadId":"x"}})"};
        }
        if (command == "scopes") {
            return {head + R"(,"body":{"scopes":[{"name":"Locals","variablesReference":-5},{"name":"Registers","variablesReference":{}},[]]}})"};
        }
        if (command == "variables") {
            return {head + R"(,"body":{"variables":[{"name":null},3,{"name":"x","value":{},"variablesReference":1e40}]}})"};
        }
        return {};
    })));
    ASSERT_TRUE(session.launch(anything()).ok);
    const Snapshot s = session.waitForStop();
    EXPECT_EQ(s.state, SessionState::Paused) << say(s);
    EXPECT_EQ(s.stack.size(), 5u);
    std::vector<Variable> locals;
    EXPECT_TRUE(session.locals(locals).ok);
    std::vector<RegisterValue> registers;
    EXPECT_FALSE(session.registers(registers).ok);
    std::vector<std::uint8_t> bytes;
    EXPECT_FALSE(session.readMemory(16, 4, bytes).ok);   // not offered
    ASSERT_TRUE(session.stepOver().ok);
    EXPECT_EQ(session.waitForStop().stop.kind, StopKind::Break);
}

struct FakeTerminal : ProgramTerminal {
    std::uint32_t run(const Program& program, const std::function<bool()>&, std::string& error) override {
        ran.push_back(program.args.empty() ? "" : program.args.front());
        error = "no room";
        return pid;
    }
    std::string open(const std::function<bool()>&, std::string&) override { return {}; }
    void ended(std::optional<int>) override { ++ends; }

    std::uint32_t pid = 0;
    std::vector<std::string> ran;
    std::atomic<int> ends{0};
};

// The program is started in the terminal while it is launched, and at no other time.
TEST(DapSession, OnlyALaunchStartsSomethingInTheTerminal) {
    const char* const ask = R"({"type":"request","seq":4,"command":"runInTerminal","arguments":{"args":["there"]}})";
    const auto terminal = std::make_shared<FakeTerminal>();
    terminal->pid = 7;
    DapSession::Options options = optionsFor(scripted([ask](const std::string& command, const std::string& head) -> std::vector<std::string> {
        return command == "stackTrace" ? std::vector<std::string>{ask, head + "}"} : std::vector<std::string>{};
    }));
    options.terminal = terminal;
    {
        DapSession session(options);
        ASSERT_TRUE(session.launch(anything()).ok);
        EXPECT_EQ(session.waitForStop().state, SessionState::Paused);
        std::vector<Variable> locals;
        session.locals(locals);   // after the request, on the same thread
        EXPECT_EQ(session.snapshot().state, SessionState::Paused);
        EXPECT_TRUE(terminal->ran.empty()) << "it was launched already";
    }
    EXPECT_GE(terminal->ends, 1);
}

TEST(DapSession, TerminateDoesNotWaitForAnAnswer) {
    std::atomic<bool> asked{false};
    DapSession session(optionsFor(scripted([&asked](const std::string& command, const std::string&) -> std::vector<std::string> {
        if (command != "evaluate") {
            return {};
        }
        asked = true;
        return {R"({"type":"event","event":"nothing"})"};
    })));
    ASSERT_TRUE(session.launch(anything()).ok);
    ASSERT_EQ(session.waitForStop().state, SessionState::Paused);
    std::thread other([&session] { EXPECT_FALSE(session.evaluate("x").ok); });
    while (!asked) {
        std::this_thread::yield();
    }
    const auto start = std::chrono::steady_clock::now();
    session.terminate();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));   // evaluate's own limit is 10
    other.join();
    EXPECT_EQ(session.snapshot().state, SessionState::Exited);
}

TEST(DapSession, OneProgramAtATimeAndNoDumps) {
    DapSession session(optionsFor(scripted([](const std::string&, const std::string&) { return std::vector<std::string>(); })));
    EXPECT_EQ(session.snapshot().state, SessionState::Idle);
    EXPECT_FALSE(session.openDump(paths::CheckedPath::check(L"C:\\x.dmp")).ok);
    ASSERT_TRUE(session.launch(anything()).ok);
    EXPECT_FALSE(session.launch(anything()).ok);
    session.waitForStop();
    EXPECT_FALSE(session.attach(5).ok);
    session.terminate();
    EXPECT_TRUE(session.attach(5).ok);
    EXPECT_THROW(DapSession{DapSession::Options{}}, std::runtime_error);
}
