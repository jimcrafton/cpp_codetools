// remote/agent.h against the real agent in WSL, directly and over ssh: put there, started, given jobs, and gone with all it ran.
// The host's home folder is one made for the test, so the user's ~/.codetools isn't touched.
#include "wslssh.h"

#include <remote/agent.h>
#include <remote/shell.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace remote;

namespace {

bool hasProgram() {
    std::error_code ec;
    return wslssh::hasWsl() && std::filesystem::exists(std::filesystem::path(AGENT_PROGRAMS) / "codetools_agent-linux-x86_64", ec);
}

std::string wsl(const std::string& script) {
    std::string out = wslssh::outputOf("wsl.exe -e sh -c \"" + script + "\" 2>nul");
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

class Home {
public:
    Home() : folder_(wsl("mktemp -d /tmp/codetools-home-XXXXXX")) {}
    ~Home() {
        if (folder_.rfind("/tmp/codetools-home-", 0) == 0) {
            wsl("rm -rf " + folder_);
        }
    }
    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
};

// A job's messages.
struct Ran {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<std::string, std::string> streams;   // "out", "err"
    std::vector<std::string> tools;
    bool ended = false;
    int code = -1;
    bool killed = false;
    std::string error;

    Agent::OnMessage handler() {
        return [this](Message& message) {
            std::lock_guard<std::mutex> lock(mutex);
            if (message.type == "data") {
                streams[message.text("stream")] += message.data;
            } else if (message.type == "tool") {
                tools.push_back(message.text("name") + "|" + message.text("path") + "|" + message.text("version"));
            } else if (message.type == "end") {
                ended = true;
                error = message.text("error");
                const json5::value number = message.field("code");
                code = number.is_number() ? number.get<int>() : -1;
                killed = message.field("killed").get_bool(false);
            }
            changed.notify_all();
            return true;
        };
    }
    bool wait(const std::function<bool()>& ready) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(20), ready);
    }
    bool end() {
        return wait([this]() { return ended; });
    }
};

std::string request(const std::string& script, bool input = false, const std::string& folder = "/tmp") {
    return "{\"args\":[\"sh\",\"-c\"," + mcp::jsonQuote(script) + "],\"cwd\":" + mcp::jsonQuote(folder) + ",\"input\":" + (input ? "true" : "false") + "}";
}

class Connected {
public:
    Connected(const HostConnection& host, const std::string& home, const std::filesystem::path& programs = AGENT_PROGRAMS, bool proceed = true) {
        Agent::Options options;
        options.args = host.run((home.empty() ? "" : "export HOME=" + shellQuote(home) + "; ") + Agent::script(), false);
        options.env = build::currentEnvironment();
        for (const auto& [name, value] : host.environment()) {
            options.env[name] = value;
        }
        options.programs = programs;
        Agent::Events events;
        events.probed = [this, proceed](const HostInfo& info, bool wasMissing) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                probed = true;
                missing = wasMissing;
                system = info.system;
            }
            changed_.notify_all();
            if (proceed) {
                agent.proceed();
            }
        };
        events.ready = [this]() {
            std::lock_guard<std::mutex> lock(mutex_);
            ready = true;
            changed_.notify_all();
        };
        events.closed = [this](const std::string& text) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++closed;
            problem = text;
            changed_.notify_all();
        };
        std::string error;
        EXPECT_TRUE(agent.start(options, events, error)) << error;
    }
    ~Connected() { agent.stop(); }
    bool wait(const std::function<bool()>& done) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(20), done);
    }
    bool started() {
        return wait([this]() { return ready || closed > 0; }) && ready;
    }

    bool probed = false;
    bool missing = false;
    bool ready = false;
    int closed = 0;
    std::string system;
    std::string problem;

private:
    std::mutex mutex_;
    std::condition_variable changed_;

public:
    Agent agent;   // ends first
};

const WslHost& wslHost() {
    static const WslHost host("wsl.exe", "");
    return host;
}

// None of the processes is there any more, within a few seconds.
bool gone(const std::string& pids) {
    return wsl("for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25; do kill -0 " + pids + " 2>/dev/null || { echo gone; exit; }; sleep 0.2; done") == "gone";
}

std::string firstLine(Ran& ran) {
    ran.wait([&ran]() { return ran.streams["out"].find('\n') != std::string::npos; });
    std::lock_guard<std::mutex> lock(ran.mutex);
    return ran.streams["out"].substr(0, ran.streams["out"].find('\n'));
}

} // namespace

#define NEEDS_AGENT()                                                      \
    if (!hasProgram()) {                                                   \
        GTEST_SKIP() << "no WSL, or codetools_agent wasn't built with it"; \
    }

TEST(RemoteAgent, TheProgramsNameComesFromTheHostAndIsNoPath) {
    HostInfo host;
    host.system = "Linux";
    host.machine = "x86_64";
    EXPECT_EQ(Agent::programName(host), "codetools_agent-linux-x86_64");
    host.machine = "arm64";
    EXPECT_EQ(Agent::programName(host), "codetools_agent-linux-aarch64");
    host.machine = "../../evil";
    EXPECT_EQ(Agent::programName(host), "");
    host.system = "Darwin";
    host.machine = "arm64";
    EXPECT_EQ(Agent::programName(host), "codetools_agent-macos-arm64");
    host.system = "Plan9";
    EXPECT_EQ(Agent::programName(host), "");
}

TEST(RemoteAgent, ItIsPutThereOnceAndOnlyWhenToldTo) {
    NEEDS_AGENT();
    const Home home;
    {
        Connected refused(wslHost(), home.folder(), AGENT_PROGRAMS, false);
        ASSERT_TRUE(refused.wait([&]() { return refused.probed || refused.closed > 0; }));
        EXPECT_TRUE(refused.probed) << refused.problem;
        EXPECT_TRUE(refused.missing);
        EXPECT_EQ(refused.system, "Linux");
    }
    EXPECT_EQ(wsl("ls -A " + home.folder()), "") << "nothing without a yes";
    {
        Connected first(wslHost(), home.folder());
        ASSERT_TRUE(first.started()) << first.problem;
        EXPECT_TRUE(first.missing);
    }
    EXPECT_EQ(wsl("cd " + home.folder() + "/.codetools/agent && ls | wc -l && ls * && stat -c %a */codetools_agent"), "1\ncodetools_agent\n700");
    Connected second(wslHost(), home.folder());
    ASSERT_TRUE(second.started()) << second.problem;
    EXPECT_FALSE(second.missing);
    second.agent.stop();
    EXPECT_EQ(second.closed, 1);
    EXPECT_EQ(second.problem, "");
}

TEST(RemoteAgent, WithoutAProgramForTheHostItSaysSo) {
    NEEDS_AGENT();
    Connected none(wslHost(), "", std::filesystem::temp_directory_path() / "no-such-folder-here");
    ASSERT_TRUE(none.wait([&]() { return none.closed > 0; }));
    EXPECT_FALSE(none.probed);
    EXPECT_NE(none.problem.find("no helper program for Linux x86_64"), std::string::npos) << none.problem;
}

TEST(RemoteAgent, AProgramThatIsNoAgentIsAnError) {
    NEEDS_AGENT();
    const Home home;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("codetools_noagent_" + std::to_string(::GetCurrentProcessId()));
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "codetools_agent-linux-x86_64", std::ios::binary) << "#!/bin/sh\necho hello\necho sorry >&2\nexit 4\n";
    {
        Connected wrong(wslHost(), home.folder(), folder);
        ASSERT_TRUE(wrong.wait([&]() { return wrong.closed > 0; }));
        EXPECT_FALSE(wrong.ready);
        EXPECT_EQ(wrong.problem, "sorry");
    }
    std::filesystem::remove_all(folder);
}

TEST(RemoteAgent, ItListsTheHostsTools) {
    NEEDS_AGENT();
    const Home home;
    Connected host(wslHost(), home.folder());
    ASSERT_TRUE(host.started()) << host.problem;
    Ran ran;
    ASSERT_NE(host.agent.open("tools", "{}", ran.handler()), 0u);
    ASSERT_TRUE(ran.end());
    bool cmake = false;
    for (const std::string& tool : ran.tools) {
        cmake = cmake || (tool.rfind("cmake|/", 0) == 0 && tool.find("cmake version ") != std::string::npos);
    }
    EXPECT_TRUE(cmake) << (ran.tools.empty() ? "none" : ran.tools.front());
}

TEST(RemoteAgent, ItRunsPrograms) {
    NEEDS_AGENT();
    const Home home;
    Connected host(wslHost(), home.folder());
    ASSERT_TRUE(host.started()) << host.problem;

    Ran plain;
    ASSERT_NE(host.agent.open("process", request("pwd; echo oops >&2; echo '\xC5\xBC $X \"q\"'; exit 7", false, "/usr"), plain.handler()), 0u);
    ASSERT_TRUE(plain.end());
    EXPECT_EQ(plain.streams["out"], "/usr\n\xC5\xBC $X \"q\"\n");
    EXPECT_EQ(plain.streams["err"], "oops\n");
    EXPECT_EQ(plain.code, 7);
    EXPECT_FALSE(plain.killed);

    // 5 MB there and back: many times what may be under way.
    Ran cat;
    const std::uint32_t job = host.agent.open("process", request("cat", true), cat.handler());
    ASSERT_NE(job, 0u);
    std::string big;
    for (std::size_t i = 0; i < 5u << 20; ++i) {
        big += static_cast<char>(i * 7 % 253);
    }
    EXPECT_TRUE(host.agent.write(job, big)) << host.problem;
    EXPECT_TRUE(host.agent.send(job, "eof"));
    ASSERT_TRUE(cat.end());
    EXPECT_TRUE(cat.streams["out"] == big);
    EXPECT_EQ(cat.code, 0);

    for (const std::string& wrong : {std::string("{}"), std::string("{\"args\":[\"sh\"]}"), std::string("{\"args\":[\"no-such-program\"],\"cwd\":\"/\"}"),
                                     std::string("{\"args\":[\"sh\"],\"cwd\":\"/no/such/folder\"}"), std::string("{\"args\":[\"sh\"],\"cwd\":\"relative\"}")}) {
        Ran none;
        ASSERT_NE(host.agent.open("process", wrong, none.handler()), 0u);
        ASSERT_TRUE(none.end()) << wrong;
        EXPECT_FALSE(none.error.empty()) << wrong;
    }
}

TEST(RemoteAgent, CancelEndsTheWholeTreeAndTheOthersGoOn) {
    NEEDS_AGENT();
    const Home home;
    Connected host(wslHost(), home.folder());
    ASSERT_TRUE(host.started()) << host.problem;
    Ran other;
    const std::uint32_t kept = host.agent.open("process", request("cat", true), other.handler());
    Ran ran;
    const std::uint32_t job = host.agent.open("process", request("sleep 1000 & a=$!; sleep 1000 & echo $$ $a $!; wait"), ran.handler());
    const std::string pids = firstLine(ran);
    ASSERT_FALSE(pids.empty());
    host.agent.cancel(job);
    ASSERT_TRUE(ran.end());
    EXPECT_TRUE(ran.killed) << ran.error << ", " << host.problem;
    for (const std::string& pid : {pids.substr(0, pids.find(' ')), pids.substr(pids.rfind(' ') + 1)}) {
        EXPECT_TRUE(gone(pid));
    }
    EXPECT_TRUE(host.agent.write(kept, "still here\n"));
    EXPECT_EQ(firstLine(other), "still here");
}

// The step's "Done when": closing the connection leaves nothing running there, also what hides from its group, with output nobody reads.
void closingLeavesNothing(const HostConnection& connection, bool kill) {
    const Home home;
    auto host = std::make_unique<Connected>(connection, home.folder());
    ASSERT_TRUE(host->started()) << host->problem;
    Ran ran;
    ASSERT_NE(host->agent.open("process", request("echo $PPID $$ $(sh -c 'sleep 1000 >/dev/null & echo $!') $(setsid sh -c 'sleep 1000 >/dev/null & echo $!'); exec yes >&2"), ran.handler()), 0u);
    const std::string pids = firstLine(ran);
    ASSERT_NE(pids.find(' '), std::string::npos);
    ASSERT_NE(wsl("kill -0 " + pids + " && echo all"), "") << "they run";
    if (kill) {
        host->agent.process().kill();   // as when ssh.exe or codetools crashes
        ASSERT_TRUE(host->wait([&]() { return host->closed > 0; }));
        EXPECT_EQ(host->problem, "the connection was lost");
        EXPECT_TRUE(ran.end()) << "its jobs are told";
        EXPECT_FALSE(ran.error.empty());
        EXPECT_EQ(host->agent.open("tools", "{}", {}), 0u);
    }
    host.reset();
    std::string left = pids + " ";
    for (std::size_t at = 0; at < left.size();) {
        const std::size_t space = left.find(' ', at);
        const std::string pid = left.substr(at, space - at);
        EXPECT_TRUE(gone(pid)) << pid << " of " << pids;
        at = space + 1;
    }
}

TEST(RemoteAgent, ClosingTheConnectionLeavesNothingRunning) {
    NEEDS_AGENT();
    closingLeavesNothing(wslHost(), false);
    closingLeavesNothing(wslHost(), true);
}

TEST(RemoteAgent, OverSshToo) {
    NEEDS_AGENT();
    const wslssh::Host server;
    if (!server.available()) {
        GTEST_SKIP() << wslssh::Host::kMissing;
    }
    server.trust();
    const SshHost ssh("C:/Windows/System32/OpenSSH/ssh.exe", wslssh::Host::kAddress, server.config());
    closingLeavesNothing(ssh, false);
    closingLeavesNothing(ssh, true);
}
