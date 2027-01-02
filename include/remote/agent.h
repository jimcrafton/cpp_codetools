// codetools' side of the agent (src/agent): gets it onto the host when it isn't there, starts it, and gives it jobs. One connection, on stdin
// and stdout of one ssh.exe or wsl.exe; the agent and all it started end with it.
#pragma once

#include "remote/host.h"
#include "remote/link.h"

#include <build/process.h>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace remote {

class Agent {
public:
    static constexpr std::size_t kMaxGreeting = 256u * 1024u;   // what a host may print before the agent starts
    static constexpr std::size_t kMaxProgram = 64u * 1024u * 1024u;
    static constexpr int kPingSeconds = 30;   // the agent ends itself after kSilentSeconds without a word
    static constexpr int kSilentSeconds = 300;

    // On a worker thread; they must not block.
    struct Events {
        // Connected. Nothing happens until proceed(). missing: the agent isn't on the host, and proceed() puts it there.
        std::function<void(const HostInfo& host, bool missing)> probed;
        std::function<void()> ready;
        // The last one, also after stop(). problem: for the user; empty after stop().
        std::function<void(const std::string& problem)> closed;
        std::function<void(const std::string& line)> errorLine;   // what ssh, wsl or the agent says
    };
    struct Options {
        std::vector<std::string> args;    // HostConnection::run(script())
        build::Environment env;
        std::filesystem::path programs;   // the folder with codetools_agent-linux-x86_64 and the others
        std::vector<std::string> toolFolders;   // on the host: before the PATH there, for all it finds and runs
    };
    // A job's messages; its last one is "end". On a worker thread. True: done with the data (Link::OnMessage).
    using OnMessage = std::function<bool(Message& message)>;

    Agent() = default;
    ~Agent();   // stop()
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;

    // What the host's shell runs: says what the host is, then does as it is told on its input.
    static std::string script();
    // The program's file name for a host; empty: a host it can't be for.
    static std::string programName(const HostInfo& host);

    // The local process, for whoever must know it before it runs (ssh's questions).
    build::Process& process() { return process_; }
    bool start(const Options& options, Events events, std::string& error);
    void proceed();
    bool ready();   // also when it has ended since
    // Ends the connection and waits for the worker. Not from an event.
    void stop();

    // A job on the host. 0: not connected (onMessage isn't called).
    std::uint32_t open(const std::string& type, const std::string& fields, OnMessage onMessage);
    bool send(std::uint32_t job, const std::string& type, const std::string& fields = "{}");
    // Blocks while the host is behind: not on the UI thread.
    bool write(std::uint32_t job, const std::string& data);
    void consumed(std::uint32_t job, std::size_t bytes);
    // The job ends soon, with its "end".
    void cancel(std::uint32_t job);

private:
    enum class Phase { Idle, Probing, Probed, Starting, Ready };

    void receive(const char* data, std::size_t size);
    void line(const std::string& text);
    bool message(Message& message);
    void ended(int exitCode);
    void fail(const std::string& problem);
    bool loadProgram();
    void work();   // the worker: sends the program, then pings

    Options options_;
    Events events_;
    build::Process process_;
    std::mutex mutex_;
    std::condition_variable changed_;
    Phase phase_ = Phase::Idle;
    bool stopping_ = false;
    bool proceed_ = false;
    bool missing_ = false;
    std::string problem_;                    // why it ends, when we know better than the exit code
    std::vector<std::string> errorLines_;    // the last ones
    std::string greeting_;                   // receive()'s, until the agent speaks
    std::size_t greeted_ = 0;
    std::vector<std::string> lines_;
    HostInfo host_;
    std::string program_;                    // the file's bytes
    std::string id_;                         // of its content: the folder's name on the host
    std::unique_ptr<Link> link_;
    std::map<std::uint32_t, OnMessage> jobs_;
    std::uint32_t lastJob_ = 0;
    std::thread worker_;
};

} // namespace remote
