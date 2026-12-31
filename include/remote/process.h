// A program on the host, used like build::Process, and the names a project's files have on both sides.
#pragma once

#include "remote/agent.h"

#include <build/process.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace remote {

struct HostProcessOptions {
    std::vector<std::string> args;   // args[0]: a full path, or found on the PATH there
    std::string cwd;                 // absolute
    std::vector<std::pair<std::string, std::string>> env;   // on top of the host's
    std::size_t maxLineBytes = 0;    // as build::ProcessOptions
    std::function<void(std::size_t bytes)> oversizeLine;
};

// The fields of the agent's "process" job. input: it gets "data" and "eof".
std::string processFields(const HostProcessOptions& options, bool input);

class HostProcess {
public:
    // The last call. problem: why there is no exit code (it didn't start, the connection was lost); empty: there is one.
    using ExitHandler = std::function<void(int exitCode, const std::string& problem)>;

    HostProcess() = default;
    ~HostProcess();   // kill(), and no handler is called any more; doesn't wait for the host
    HostProcess(const HostProcess&) = delete;
    HostProcess& operator=(const HostProcess&) = delete;

    // The handlers run on the connection's thread. False, with `error`: not connected.
    bool start(std::shared_ptr<Agent> agent, const HostProcessOptions& options, build::LineHandler onLine, ExitHandler onExit, std::string& error);
    // It and all it started there; onExit still comes, with build::Process::kKilledExitCode.
    void kill();
    void wait();
    bool running() const;

private:
    struct State;
    std::shared_ptr<Agent> agent_;
    std::shared_ptr<State> state_;
};

// One folder here and its copy there.
class PathMap {
public:
    PathMap(const std::filesystem::path& local, std::string remote);

    const std::filesystem::path& local() const { return local_; }
    const std::string& remote() const { return remote_; }

    // Empty: not in the folder.
    std::string toRemote(const std::filesystem::path& local) const;
    // Empty: not in the folder. "a/../b" is b.
    std::filesystem::path toLocal(const std::string& remote) const;

private:
    std::filesystem::path local_;
    std::string remote_;
};

} // namespace remote
